#include "Common.h"
#include "Storage.h"
#include "Menu.h"
#include "Themes.h"
#include "Utils.h"
#include "Backup.h"
#include "NetRadio.h"
#include "NetShare.h"
#include "Subsonic.h"
#include "Podcast.h"
#include "Qtfm.h"
#include "NetConn.h"

#include <LittleFS.h>
#include <time.h>

//
// A full configuration dump that survives a complete flash erase.
//
// Everything the receiver stores in NVS is written to one plain text file:
// the global settings, the per-band tuning state including the SSB
// calibration, both VFO slots, the Wi-Fi credentials, the web login and all
// 99 memory channels. Flashing at 0x0 wipes the settings partition along with
// the application, so this file is the only way to get a receiver back to the
// way it was without touching the menus again.
//
// The format is deliberately boring: one "key=value" per line, "#" starts a
// comment, unknown keys are ignored. That way the file stays readable and a
// value can be edited by hand before importing it.
//

#define BACKUP_FORMAT 1

// Set by the web task once the upload finished, cleared by the main task.
static volatile bool restoreRequested = false;
static volatile bool restoreActive = false;

// Non-zero once a restart has been scheduled, so the HTTP response can be
// flushed before the device goes down.
static uint32_t restartAt = 0;

// Filled in by backupTick() so the result page can report what happened.
static int restoreApplied = 0;
static int restoreSkipped = 0;
static const char *restoreError = nullptr;

//
// Helpers
//

static void backupLine(String &out, const char *key, long value)
{
  out += key;
  out += '=';
  out += String(value);
  out += '\n';
}

static void backupValue(String &out, const char *key, const String &value)
{
  out += key;
  out += '=';
  out += value;
  out += '\n';
}

// Decimal only: no signs, no suffixes, no whitespace.
static bool parseNumber(const String &text, long minimum, long maximum, long &result)
{
  if(!text.length() || text.length() > 11) return false;

  size_t start = text[0] == '-' ? 1 : 0;
  if(start >= text.length()) return false;
  for(size_t i = start; i < text.length(); i++)
    if(text[i] < '0' || text[i] > '9') return false;

  long value = strtol(text.c_str(), nullptr, 10);
  if(value < minimum || value > maximum) return false;
  result = value;
  return true;
}

// Split "a|b|c" into count numeric fields.
static bool parseFields(const String &line, char separator, long *values, int count)
{
  int start = 0;
  for(int i = 0; i < count; i++)
  {
    int end = i == count - 1 ? (int)line.length() : line.indexOf(separator, start);
    if(end < 0 || end < start) return false;
    if(!parseNumber(line.substring(start, end), LONG_MIN, LONG_MAX, values[i])) return false;
    start = end + 1;
  }
  return true;
}

static String backupUnescape(const String &in)
{
  String out;
  out.reserve(in.length());
  for(size_t i = 0; i < in.length(); i++)
  {
    char c = in[i];
    if(c == '\\' && i + 1 < in.length())
    {
      char n = in[++i];
      if(n == 'n') out += '\n';
      else if(n == 'r') out += '\r';
      else if(n == '\\') out += '\\';
      else { out += c; out += n; }
    }
    else out += c;
  }
  return out;
}

static String backupTimestamp()
{
  time_t now = time(nullptr);
  if(now < 1600000000L) return String("未对时");

  // The header is read by people, so print local time and name the zone it
  // used instead of raw UTC.
  int offsetMinutes = getCurrentUTCOffset() * 15;
  now += offsetMinutes * 60;
  struct tm fields;
  gmtime_r(&now, &fields);
  char text[24];
  strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &fields);

  char zone[16];
  int magnitude = abs(offsetMinutes);
  snprintf(zone, sizeof(zone), " (UTC%c%02d:%02d)",
           offsetMinutes < 0? '-' : '+', magnitude / 60, magnitude % 60);
  return String(text) + zone;
}

//
// Export
//

String backupBuild()
{
  String out;
  out.reserve(12288);

  out += "# esp32-net 配置文件\n";
  out += "# 固件 ";
  out += VER_NAME;
  out += " · 导出时间 ";
  out += backupTimestamp();
  out += "\n";
  out += "#\n";
  out += "# 恢复：浏览器打开 http://<收音机IP>/config ，页面最下方「配置备份」\n";
  out += "#       选择本文件后点「导入并重启」，设备会自动重启并套用配置。\n";
  out += "# 注意：文件里含 Wi-Fi 密码与 Web 登录密码，请勿外传。\n";
  out += "\n";

  backupLine(out, "format", BACKUP_FORMAT);
  backupLine(out, "app", VER_APP);
  backupLine(out, "settings.version", VER_SETTINGS);
  backupLine(out, "bands.version", VER_BANDS);
  backupLine(out, "memories.version", VER_MEMORIES);

  out += "\n# ---- 全局设置 ----\n";
  backupLine(out, "settings.Volume",        volume);
  backupLine(out, "settings.Band",          bandIdx);
  backupLine(out, "settings.WiFiMode",      wifiModeIdx);
  backupLine(out, "settings.Brightness",    currentBrt);
  backupLine(out, "settings.FmAGC",         FmAgcIdx);
  backupLine(out, "settings.AmAGC",         AmAgcIdx);
  backupLine(out, "settings.SsbAGC",        SsbAgcIdx);
  backupLine(out, "settings.AmAVC",         AmAvcIdx);
  backupLine(out, "settings.SsbAVC",        SsbAvcIdx);
  backupLine(out, "settings.AmSoftMute",    AmSoftMuteIdx);
  backupLine(out, "settings.SsbSoftMute",   SsbSoftMuteIdx);
  backupLine(out, "settings.Sleep",         currentSleep);
  backupLine(out, "settings.OffTimer",      offTimerMinutes);
  backupLine(out, "settings.StbyTimer",     standbyTimerMinutes);
  backupLine(out, "settings.Theme",         themeIdx);
  backupLine(out, "settings.RDSMode",       rdsModeIdx);
  backupLine(out, "settings.SleepMode",     sleepModeIdx);
  backupLine(out, "settings.ZoomMenu",      zoomMenu ? 1 : 0);
  backupLine(out, "settings.ScrollReverse", scrollDirection < 0 ? 1 : 0);
  backupLine(out, "settings.EncHalfStep",   encoderHalfStep ? 1 : 0);
  backupLine(out, "settings.UTCOffset",     utcOffsetIdx);
  backupLine(out, "settings.FmRegion",      FmRegionIdx);
  backupLine(out, "settings.FmStereoMode",  fmStereoIdx);
  backupLine(out, "settings.AudioClamp",    audioClamp ? 1 : 0);
  backupLine(out, "settings.UILayout",      uiLayoutIdx);
  backupLine(out, "settings.BLEMode",       bleModeIdx);
  backupLine(out, "settings.USBMode",       usbModeIdx);
  backupLine(out, "settings.TCPMode",       tcpModeIdx);
  {
    // Battery divider factor: the only float in the settings block.
    char cal[8];
    snprintf(cal, sizeof(cal), "%.2f", batteryCalibration());
    backupValue(out, "settings.BattCal", cal);
  }

  out += "settings.Squelch=";
  for(int i = 0; i < 4; i++)
  {
    if(i) out += ',';
    out += String(currentSquelch[i]);
  }
  out += '\n';

  out += "\n# ---- Wi-Fi 与 Web 登录 ----\n";
  {
    // backupBuild() runs on the web task while the receiver task owns the
    // global Preferences object, so a private instance is used here.
    static Preferences backupPrefs;
    backupPrefs.begin("network", true, STORAGE_PARTITION);
    for(int j = 0; j < 3; j++)
    {
      char key[16];
      snprintf(key, sizeof(key), "network.ssid%d", j + 1);
      backupValue(out, key, backupPrefs.getString((String("wifissid") + String(j + 1)).c_str(), ""));
      snprintf(key, sizeof(key), "network.pass%d", j + 1);
      backupValue(out, key, backupPrefs.getString((String("wifipass") + String(j + 1)).c_str(), ""));
    }
    backupLine(out, "network.scanhidden", backupPrefs.getBool("wifiscanhidden", false) ? 1 : 0);
    backupValue(out, "network.loginusername", backupPrefs.getString("loginusername", ""));
    backupValue(out, "network.loginpassword", backupPrefs.getString("loginpassword", ""));
    backupPrefs.end();
  }

  out += "\n# ---- 波段：频率(Hz)|模式|步进|带宽|USB校准|LSB校准 ----\n";
  for(int i = 0; i < getTotalBands(); i++)
  {
    const Band &band = bands[i];
    // bands[].currentFreq only follows memory/VFO recalls, so the band the
    // receiver is tuned to right now has to come from the live frequency.
    uint32_t freq = i == bandIdx ? currentFrequency : band.currentFreq;
    char key[24];
    snprintf(key, sizeof(key), "band.%d", i);
    out += key;
    out += '=';
    out += String(freq);
    out += '|';
    out += String((int)band.bandMode);
    out += '|';
    out += String((int)band.currentStepIdx);
    out += '|';
    out += String((int)band.bandwidthIdx);
    out += '|';
    out += String(band.usbCal);
    out += '|';
    out += String(band.lsbCal);
    out += "   # ";
    out += band.bandName;
    out += '\n';
  }


  return out;
}

// One parsed line. Returns true when the key was recognised and accepted.
//
// Import
//

//
// 网络播放 section. The values are buffered while the backup file is parsed
// and written to LittleFS after the loop; the device restarts afterwards, so
// the NetRadio/NetShare loaders pick everything up on boot.
//
static bool nrPinsSeen = false;
static int nrBclk = 0, nrLrc = 0, nrDout = 0;
static int nrVolume = -1;
static int nrLoop = -1;
static bool nrBlankSeen = false, nrSleepSeen = false;
static int nrBlankSec = 0, nrSleepMin = 0;
static bool nrBriSeen = false;
static int nrBrightness = 0;
static String nrPlaylist;
static String nrQtfm;
static bool nrSambaSeen = false, nrDavSeen = false;
static String nrSmbHost, nrSmbShare, nrSmbUser, nrSmbPass;
static String nrDavUrl, nrDavUser, nrDavPass;
static bool nrSubSeen = false;
static int nrSubPort = 0;
static bool nrSubHttps = false;
static String nrSubHost, nrSubUser, nrSubPass, nrSubPath;
// 播客订阅: bare "组名,URL" lines under the 播客 section header, collected here
// and written once (podcastSetFeedText replaces the whole list).
static bool nrPodFeedsSeen = false;
static String nrPodFeeds;

// 网络共享的连接列表（R135）：备份文件中 "# ---- Samba ----" 这类分节下的
// 行先原样攒起来，文件读完一次性交给 ncSetText() 校验，避免半截生效。
static int nrConnKind = -1;
static String nrConnText;

static bool applyNetRadioBackup(const String &name, const String &value)
{
  if(name == "pins")
  {
    long p[3];
    if(!parseFields(value, ',', p, 3)) return false;
    if(p[0] < 1 || p[0] > 48 || p[1] < 1 || p[1] > 48 || p[2] < 1 || p[2] > 48 ||
       p[0] == p[1] || p[0] == p[2] || p[1] == p[2]) return false;
    nrBclk = (int)p[0]; nrLrc = (int)p[1]; nrDout = (int)p[2];
    nrPinsSeen = true;
    return true;
  }
  if(name == "volume")
  {
    long v;
    if(!parseNumber(value, 0, NETRADIO_VOL_MAX, v)) return false;
    nrVolume = (int)v;
    return true;
  }
  if(name == "loop")
  {
    long v;
    if(!parseNumber(value, 0, 2, v)) return false;
    nrLoop = (int)v;
    return true;
  }
  if(name == "blank")
  {
    // 熄屏: seconds, 0 = off, 5 s steps.
    long v;
    if(!parseNumber(value, 0, 90, v) || (v % 5)) return false;
    nrBlankSec = (int)v;
    nrBlankSeen = true;
    return true;
  }
  if(name == "sleep")
  {
    // 休眠: minutes, 0 = off, 1 or 5..300 in 5 minute steps.
    long v;
    if(!parseNumber(value, 0, 300, v) || (v && v != 1 && (v % 5))) return false;
    nrSleepMin = (int)v;
    nrSleepSeen = true;
    return true;
  }
  if(name == "brightness")
  {
    // 网络播放 brightness, 0 = follow the radio's.
    long v;
    if(!parseNumber(value, 0, 255, v)) return false;
    nrBrightness = (int)v;
    nrBriSeen = true;
    return true;
  }
  if(name == "theme")
  {
    // 网络播放 border colour: 0 赤 .. 6 紫.
    long v;
    if(!parseNumber(value, 0, NETRADIO_THEME_COUNT - 1, v)) return false;
    return(netRadioSetTheme((int)v));
  }
  if(name == "board")
  {
    // 音频输出板型: 0 = MAX98357 直推, 1 = PCM5102 + NS4160。
    long v;
    if(!parseNumber(value, 0, NETRADIO_BOARD_COUNT - 1, v)) return false;
    return(netRadioSetBoard((int)v));
  }
  if(name == "playlist")
  {
    // Old format: the whole list escaped onto one line.
    if(value.length() > 512U * 1024U) return false;
    nrPlaylist += backupUnescape(value);
    if(nrPlaylist.length() && nrPlaylist[nrPlaylist.length() - 1] != '\n')
      nrPlaylist += '\n';
    return true;
  }
  if(name == "station")
  {
    // New format: one "name,url" station per line. Appended in file order.
    if(value.length() > 512) return false;
    if(nrPlaylist.length() + value.length() + 1 > 512U * 1024U) return false;
    nrPlaylist += value;
    nrPlaylist += '\n';
    return true;
  }
  if(name == "qtfmtab")
  {
    // 蜻蜓FM 电台列表：新格式 [组名] + 台名,URL，独立于网络收音机列表。
    if(value.length() > 512) return false;
    if(nrQtfm.length() + value.length() + 2 > 200U * 1024U) return false;
    nrQtfm += value;
    nrQtfm += '\n';
    return true;
  }
  if(name == "samba")
  {
    // host|share|user|pass — exactly four fields, '|' is rejected on save.
    int p1 = value.indexOf('|');
    int p2 = (p1 < 0) ? -1 : value.indexOf('|', p1 + 1);
    int p3 = (p2 < 0) ? -1 : value.indexOf('|', p2 + 1);
    if(p3 < 0 || value.indexOf('|', p3 + 1) >= 0) return false;
    nrSmbHost  = value.substring(0, p1);
    nrSmbShare = value.substring(p1 + 1, p2);
    nrSmbUser  = value.substring(p2 + 1, p3);
    nrSmbPass  = value.substring(p3 + 1);
    nrSambaSeen = true;
    return true;
  }
  if(name == "webdav")
  {
    // url|user|pass — exactly three fields.
    int p1 = value.indexOf('|');
    int p2 = (p1 < 0) ? -1 : value.indexOf('|', p1 + 1);
    if(p2 < 0 || value.indexOf('|', p2 + 1) >= 0) return false;
    nrDavUrl  = value.substring(0, p1);
    nrDavUser = value.substring(p1 + 1, p2);
    nrDavPass = value.substring(p2 + 1);
    nrDavSeen = true;
    return true;
  }
  if(name == "podcast")
  {
    if(value.length() >= PODCAST_URL_LEN) return false;
    netRadioSetPodcastUrl(value.c_str());
    return true;
  }
  if(name == "podfeed")
  {
    // New format: one bare "组名,URL" line per subscription.
    if(value.length() > 512) return false;
    if(nrPodFeeds.length() + value.length() + 1 > 8U * 1024U) return false;
    nrPodFeeds += value;
    nrPodFeeds += '\n';
    nrPodFeedsSeen = true;
    return true;
  }
  if(name == "podfeeds")
  {
    // Subscription list with its groups ("组名,URL" per line, escaped).
    String text = backupUnescape(value);
    return(podcastSetFeedText(text.c_str()));
  }
  if(name == "subsonic")
  {
    // host|port|user|pass|https|path — six fields.
    int p1 = value.indexOf('|');
    int p2 = (p1 < 0) ? -1 : value.indexOf('|', p1 + 1);
    int p3 = (p2 < 0) ? -1 : value.indexOf('|', p2 + 1);
    int p4 = (p3 < 0) ? -1 : value.indexOf('|', p3 + 1);
    int p5 = (p4 < 0) ? -1 : value.indexOf('|', p4 + 1);
    if(p5 < 0 || value.indexOf('|', p5 + 1) >= 0) return false;
    nrSubHost  = value.substring(0, p1);
    nrSubPort  = value.substring(p1 + 1, p2).toInt();
    nrSubUser  = value.substring(p2 + 1, p3);
    nrSubPass  = value.substring(p3 + 1, p4);
    nrSubHttps = value.substring(p4 + 1, p5).toInt() != 0;
    nrSubPath  = value.substring(p5 + 1);
    nrSubSeen = true;
    return true;
  }
  return false;
}

// Write the buffered 网络播放 files, once, after the backup file has been
// parsed. Only the keys that were present in the file are touched, so older
// backups leave the stored network playback configuration as it is.
static void restoreNetRadioFiles()
{
  if(!nrPinsSeen && nrVolume < 0 && nrLoop < 0 && !nrPlaylist.length() &&
     !nrQtfm.length() &&
     !nrSambaSeen && !nrDavSeen && !nrSubSeen && !nrPodFeedsSeen &&
     !nrBlankSeen && !nrSleepSeen && !nrBriSeen)
    return;

  // -1 leaves a stored value untouched, so a backup that only carries some of
  // these keys keeps the rest (NetRadio rewrites the whole "cfg3" file).
  if(nrPinsSeen || nrVolume >= 0 || nrBlankSeen || nrSleepSeen)
    netRadioRestoreConfig(nrPinsSeen ? nrBclk : -1, nrPinsSeen ? nrLrc : -1,
                          nrPinsSeen ? nrDout : -1, nrVolume,
                          nrBlankSeen ? nrBlankSec : -1,
                          nrSleepSeen ? nrSleepMin : -1);

  // Brightness is stored by its own setter; it rewrites the same config file.
  if(nrBriSeen) netRadioSetBrightness(nrBrightness);

  if(nrPlaylist.length())
  {
    File f = LittleFS.open(NETRADIO_PATH, "w");
    if(f) { f.print(nrPlaylist); f.close(); }
  }

  // 蜻蜓FM 电台列表写自己的 /qtfm.txt，和上面的网络收音机列表互不影响。
  if(nrQtfm.length())
    qtfmSetTableText(nrQtfm);

  if(nrLoop >= 0)
    netShareSetLoopMode(nrLoop);

  if(nrSambaSeen || nrDavSeen)
  {
    // Preserve the side that the backup file did not contain.
    netShareConfigSave(
      nrSambaSeen ? nrSmbHost.c_str()  : netShareSmbHost(),
      nrSambaSeen ? nrSmbShare.c_str() : netShareSmbShare(),
      nrSambaSeen ? nrSmbUser.c_str()  : netShareSmbUser(),
      nrSambaSeen ? nrSmbPass.c_str()  : netShareSmbPass(),
      nrDavSeen   ? nrDavUrl.c_str()   : netShareDavUrl(),
      nrDavSeen   ? nrDavUser.c_str()  : netShareDavUser(),
      nrDavSeen   ? nrDavPass.c_str()  : netShareDavPass());
  }

  if(nrSubSeen)
    subsonicConfigSave(nrSubHost.c_str(), nrSubPort, nrSubUser.c_str(),
                       nrSubPass.c_str(), nrSubHttps, nrSubPath.c_str());

  if(nrPodFeedsSeen)
    podcastSetFeedText(nrPodFeeds.c_str());

  // The import reboots the unit: the network settings are saved 5 s after a
  // change in normal use, so force them out now or the reboot loses them.
  netRadioConfigFlush();
  netShareConfigFlush();
}

// One parsed line. Returns true when the key was recognised and accepted.
static bool applySetting(const String &name, const String &value, long &parsed)
{
  if(name == "BattCal")
  {
    // Battery divider: "2.11"-style decimal, 1.50..3.00.
    bool dot = false;
    if(!value.length() || value.length() > 6) return false;
    for(size_t i = 0; i < value.length(); i++)
    {
      const char c = value[i];
      if(c == '.') { if(dot) return false; dot = true; }
      else if(c < '0' || c > '9') return false;
    }
    const float factor = value.toFloat();
    if(factor < 1.50f || factor > 3.00f) return false;
    batterySetCalibration(factor);
    return true;
  }
  if(name == "Volume")        { if(!parseNumber(value, 0, 63, parsed)) return false; volume = parsed; return true; }
  if(name == "Band")          { if(!parseNumber(value, 0, getTotalBands() - 1, parsed)) return false; bandIdx = parsed; return true; }
  if(name == "WiFiMode")      { if(!parseNumber(value, 0, getTotalWiFiModes() - 1, parsed)) return false; wifiModeIdx = parsed; return true; }
  if(name == "Brightness")    { if(!parseNumber(value, 10, 255, parsed)) return false; currentBrt = parsed; return true; }
  if(name == "FmAGC")         { if(!parseNumber(value, 0, 127, parsed)) return false; FmAgcIdx = parsed; return true; }
  if(name == "AmAGC")         { if(!parseNumber(value, 0, 127, parsed)) return false; AmAgcIdx = parsed; return true; }
  if(name == "SsbAGC")        { if(!parseNumber(value, 0, 127, parsed)) return false; SsbAgcIdx = parsed; return true; }
  if(name == "AmAVC")         { if(!parseNumber(value, 0, 127, parsed)) return false; AmAvcIdx = parsed; return true; }
  if(name == "SsbAVC")        { if(!parseNumber(value, 0, 127, parsed)) return false; SsbAvcIdx = parsed; return true; }
  if(name == "AmSoftMute")    { if(!parseNumber(value, 0, 127, parsed)) return false; AmSoftMuteIdx = parsed; return true; }
  if(name == "SsbSoftMute")   { if(!parseNumber(value, 0, 127, parsed)) return false; SsbSoftMuteIdx = parsed; return true; }
  if(name == "Sleep")         { if(!parseNumber(value, 0, 255, parsed)) return false; currentSleep = parsed; return true; }
  if(name == "OffTimer")      { if(!parseNumber(value, 0, 240, parsed)) return false; offTimerMinutes = parsed; return true; }
  if(name == "StbyTimer")     { if(!parseNumber(value, 0, 240, parsed)) return false; standbyTimerMinutes = parsed; return true; }
  if(name == "Theme")         { if(!parseNumber(value, 0, getTotalThemes() - 1, parsed)) return false; themeIdx = parsed; return true; }
  if(name == "RDSMode")       { if(!parseNumber(value, 0, getTotalRDSModes() - 1, parsed)) return false; rdsModeIdx = parsed; return true; }
  if(name == "SleepMode")     { if(!parseNumber(value, 0, getTotalSleepModes() - 1, parsed)) return false; sleepModeIdx = parsed; return true; }
  if(name == "ZoomMenu")      { if(!parseNumber(value, 0, 1, parsed)) return false; zoomMenu = parsed != 0; return true; }
  if(name == "ScrollReverse") { if(!parseNumber(value, 0, 1, parsed)) return false; scrollDirection = parsed ? -1 : 1; return true; }
  if(name == "EncHalfStep")   { if(!parseNumber(value, 0, 1, parsed)) return false; setEncoderHalfStep(parsed != 0); return true; }
  if(name == "UTCOffset")     { if(!parseNumber(value, 0, getTotalUTCOffsets() - 1, parsed)) return false; utcOffsetIdx = parsed; return true; }
  if(name == "FmRegion")      { if(!parseNumber(value, 0, getTotalFMRegions() - 1, parsed)) return false; FmRegionIdx = parsed; return true; }
  // Legacy key: the stereo list gained "立体声" in the middle, so an old
  // backup's 1 still means mono. New files use FmStereoMode below.
  if(name == "FmStereo")      { if(!parseNumber(value, 0, 1, parsed)) return false; fmStereoIdx = parsed ? FM_STEREO_MONO : FM_STEREO_AUTO; return true; }
  if(name == "FmStereoMode")  { if(!parseNumber(value, 0, getTotalFMStereoModes() - 1, parsed)) return false; fmStereoIdx = parsed; return true; }
  // Note: settings.ChargeMono from a v2.45-2 backup lands in the unknown-key
  // path below and is skipped, so restoring an older file still works.
  if(name == "AudioClamp")    { if(!parseNumber(value, 0, 1, parsed)) return false; audioClamp = parsed != 0; return true; }
  if(name == "UILayout")      { if(!parseNumber(value, 0, getTotalUILayouts() - 1, parsed)) return false; uiLayoutIdx = parsed; return true; }
  if(name == "BLEMode")       { if(!parseNumber(value, 0, getTotalBluetoothModes() - 1, parsed)) return false; bleModeIdx = parsed; return true; }
  if(name == "USBMode")       { if(!parseNumber(value, 0, getTotalUSBModes() - 1, parsed)) return false; usbModeIdx = parsed; return true; }
  if(name == "TCPMode")       { if(!parseNumber(value, 0, getTotalTCPModes() - 1, parsed)) return false; tcpModeIdx = parsed; return true; }
  return false;
}

static bool applyNetwork(const String &name, const String &value, bool &written)
{
  written = true;
  if(name == "loginusername") { prefs.putString("loginusername", value); return true; }
  if(name == "loginpassword") { prefs.putString("loginpassword", value); return true; }
  if(name == "scanhidden")
  {
    long parsed;
    if(!parseNumber(value, 0, 1, parsed)) return false;
    prefs.putBool("wifiscanhidden", parsed != 0);
    return true;
  }

  for(int j = 1; j <= 3; j++)
  {
    char ssid[16], pass[16];
    snprintf(ssid, sizeof(ssid), "ssid%d", j);
    snprintf(pass, sizeof(pass), "pass%d", j);
    if(name == ssid) { prefs.putString((String("wifissid") + String(j)).c_str(), value); return true; }
    if(name == pass) { prefs.putString((String("wifipass") + String(j)).c_str(), value); return true; }
  }

  written = false;
  return false;
}

bool backupRequestRestore()
{
  if(restoreRequested || restoreActive) return false;
  restoreRequested = true;
  return true;
}

bool backupTick()
{
  // Restart once the HTTP response has had time to reach the browser.
  if(restartAt && (int32_t)(millis() - restartAt) >= 0)
  {
    restartAt = 0;
    Serial.println("Backup restored, restarting");
    Serial.flush();
    ESP.restart();
  }

  if(!restoreRequested) return false;
  restoreRequested = false;
  restoreActive = true;

  restoreApplied = 0;
  restoreSkipped = 0;
  restoreError = nullptr;
  nrPinsSeen = false; nrVolume = -1;
  nrPlaylist = "";
  nrQtfm = "";
  nrConnKind = -1;
  nrConnText = "";
  nrSambaSeen = false; nrDavSeen = false;
  nrBlankSeen = false; nrSleepSeen = false; nrBriSeen = false;

  File file = LittleFS.open(BACKUP_TMP_PATH, "r");
  if(!file)
  {
    restoreError = "找不到上传的配置文件。";
    restoreActive = false;
    return false;
  }

  bool networkOpen = false;
  bool seenFormat = false;
  // The 播客 block writes bare "组名,URL" lines, which would otherwise look
  // like radio stations; a "# ----" header switches the section.
  bool podcastSection = false;
  bool qtfmSection = false;

  while(file.available())
  {
    String line = file.readStringUntil('\n');
    line.trim();
    if(!line.length() || line[0] == '#')
    {
      if(line.startsWith("# ----"))
      {
        podcastSection = line.indexOf("播客") >= 0;
        qtfmSection    = line.indexOf("蜻蜓FM") >= 0;
        // 网络共享分节："# ---- Samba ----" 等；其它标题（如旧的合写标题
        // "# ---- Samba / WebDAV / Subsonic ----"）一律不算，保持兼容。
        nrConnKind = ncKindFromHeader(line.c_str());
        if(nrConnKind >= 0)
        {
          nrConnText += line;
          nrConnText += '\n';
        }
      }
      continue;
    }

    if(nrConnKind >= 0)
    {
      // 连接列表行：名称,字段|字段…，原样攒着，最后统一校验落盘。
      if(nrConnText.length() + line.length() + 2 < 16U * 1024U)
      {
        nrConnText += line;
        nrConnText += '\n';
      }
      restoreApplied++;
      continue;
    }

    int equals = line.indexOf('=');
    int comma = line.indexOf(',');
    // A bare "名称,URL" line is a playlist entry: the export writes stations
    // without a key. A URL may contain '=' (query strings), so the comma
    // decides — every key=value line has its '=' before any comma.
    if(equals < 0 || (comma > 0 && comma < equals))
    {
      if(qtfmSection)
      {
        if(applyNetRadioBackup("qtfmtab", line)) restoreApplied++;
        else restoreSkipped++;
        continue;
      }
      if(podcastSection)
      {
        if(comma > 0 && applyNetRadioBackup("podfeed", line)) restoreApplied++;
        else restoreSkipped++;
        continue;
      }
      // "[组名]" group lines belong to the playlist block as well, so a backup
      // restores the grouping exactly as it was exported.
      const bool groupLine = line.length() > 2 && line[0] == '[' &&
                             line[line.length() - 1] == ']';
      if((comma > 0 || groupLine) && applyNetRadioBackup("station", line))
        restoreApplied++;
      else restoreSkipped++;
      continue;
    }
    if(equals == 0) { restoreSkipped++; continue; }

    String key = line.substring(0, equals);
    String value = line.substring(equals + 1);
    key.trim();
    value.trim();

    long parsed = 0;

    if(key == "format")            { seenFormat = true; restoreApplied++; continue; }
    if(key == "app" ||
       key == "settings.version" ||
       key == "bands.version" ||
       key == "memories.version")  { restoreApplied++; continue; }

    if(key.startsWith("settings."))
    {
      String name = key.substring(9);
      if(applySetting(name, value, parsed)) restoreApplied++; else restoreSkipped++;
      continue;
    }

    if(key.startsWith("network."))
    {
      if(!networkOpen) { prefs.begin("network", false, STORAGE_PARTITION); networkOpen = true; }
      bool written = false;
      if(applyNetwork(key.substring(8), value, written) && written) restoreApplied++;
      else restoreSkipped++;
      continue;
    }

    if(key.startsWith("vfo.active"))
    {
      if(parseNumber(value, 0, 1, parsed)) { vfoIdx = parsed; restoreApplied++; }
      else restoreSkipped++;
      continue;
    }

    if(key.startsWith("netradio."))
    {
      if(applyNetRadioBackup(key.substring(9), value)) restoreApplied++;
      else restoreSkipped++;
      continue;
    }

    // Unknown keys are tolerated: a newer firmware may have added settings
    // that this build simply does not know about.
    restoreSkipped++;
  }

  file.close();
  LittleFS.remove(BACKUP_TMP_PATH);

  // 连接列表：整段校验通过才替换 /netconn.txt（顺序不变，已选中的账号也就
  // 不会跑偏），随后把每类当前账号重新写进生效配置。
  if(nrConnText.length())
  {
    String err;
    if(ncSetText(nrConnText.c_str(), err))
    {
      for(int k = 0; k < NC_KIND_COUNT; k++)
        if(ncCount(k) > 0) ncApply(k, ncActive(k));
      restoreApplied++;
    }
    else restoreSkipped++;
  }

  if(networkOpen) prefs.end();

  // Persist the 网络播放 files (playlist / I2S wiring + volume / Samba+WebDAV)
  // from the buffered values; the restart below makes the loaders read them.
  restoreNetRadioFiles();

  if(!seenFormat)
  {
    restoreError = "文件不是 esp32-net 配置文件（缺少 format 行）。";
    restoreActive = false;
    return false;
  }

  if(restoreApplied < 10)
  {
    restoreError = "配置文件里没有可用的设置项。";
    restoreActive = false;
    return false;
  }

  // prefsSave(SAVE_ALL) would overwrite the imported VFO slot with the state
  // the receiver is in right now, so drop that flag for the one save.
  bool wasInitialized = vfoInitialized;
  vfoInitialized = false;
  prefsSave(SAVE_ALL);
  vfoInitialized = wasInitialized;

  Serial.printf("Backup restored: %d applied, %d skipped\n", restoreApplied, restoreSkipped);
  Serial.flush();

  restoreActive = false;
  restartAt = millis() + 2500;
  return true;
}

int backupRestoreApplied() { return restoreApplied; }
int backupRestoreSkipped() { return restoreSkipped; }
const char *backupRestoreError() { return restoreError; }
bool backupRestoreDone()   { return restartAt != 0; }

bool backupRestorePending()
{
  return restoreRequested || restoreActive;
}
