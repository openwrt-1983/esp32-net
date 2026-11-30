#include "Common.h"
#include "Themes.h"
#include "Storage.h"
#include "Utils.h"
#include "Menu.h"
#include "BleMode.h"
#include "Draw.h"
#include "NetShare.h"
#include "SysLog.h"   // R188F: 分段计时日志需要 sysLog 声明

//
// Draw preferences write indicator
//
void drawSaveIndicator(int x, int y)
{
  if(prefsAreWritten() || switchThemeEditor())
  {
    // Draw preferences write request icon
    spr.fillRect(x+3, y+2, 3, 5, TH.save_icon);
    spr.fillTriangle(x+1, y+7, x+7, y+7, x+4, y+10, TH.save_icon);
    spr.drawLine(x, y+12, x, y+13, TH.save_icon);
    spr.drawLine(x, y+13, x+8, y+13, TH.save_icon);
    spr.drawLine(x+8, y+13, x+8, y+12, TH.save_icon);
  }
}

//
// Draw Bluetooth indicator
//
void drawBleIndicator(int x, int y)
{
  int8_t status = getBleStatus();

  // If need to draw BLE icon...
  if(status || switchThemeEditor())
  {
    uint16_t color = (status>0) ? TH.rf_icon_conn : TH.rf_icon;

    // For the editor, alternate between BLE states every ~8 seconds
    if(switchThemeEditor())
      color = millis()&0x2000? TH.rf_icon_conn : TH.rf_icon;

    spr.drawLine(x+3, y+1, x+3, y+13, color);
    spr.drawLine(x+3, y+1, x+6, y+4, color);
    spr.drawLine(x+6, y+4, x, y+10, color);
    spr.drawLine(x, y+4, x+6, y+10, color);
    spr.drawLine(x+6, y+10, x+3, y+13, color);
  }
}

//
// Draw WiFi indicator
//
void drawWiFiIndicator(int x, int y)
{
  const int8_t status = getWiFiStatus();

  // Fixed palette, independent of the theme: rf_icon_conn was pure black in
  // some themes, which made the icon vanish on the black background.
  //   绿 = 已连接, 红 = 开了 Wi-Fi 但没连上, 灰 = 未启用
  uint16_t color;
  if(switchThemeEditor())
    color = millis() & 0x2000 ? TH.rf_icon_conn : TH.rf_icon;
  else if(status > 0)
    color = 0x07E0;
  else if(status < 0)
    color = 0xF800;
  else
    color = 0x8410;

  spr.fillArc(x, 15 + y, 14, 13, 240, 300, color);
  spr.fillArc(x, 15 + y, 9, 8, 240, 300, color);
  spr.fillArc(x, 15 + y, 4, 3, 240, 300, color);
}

//
// Draw operation status
//
bool drawStatus(int x, int y)
{
  if(statusLines[0][0] || statusLines[1][0])
  {
    // Draw two lines of operation status
    spr.setTextDatum(TC_DATUM);
    spr.setTextColor(TH.rds_text);
    spr.drawString(statusLines[0], x, y, FONT_SMALL);
    spr.drawString(statusLines[1], x, y+17, FONT_SMALL);
    return(true);
  }

  return(false);
}

//
// Draw zoomed menu item
//
void drawZoomedMenu(const char *text, bool force, uint16_t color)
{
  if (!zoomMenu && !force) return;

  spr.fillSmoothRoundRect(RDS_OFFSET_X - 72 + 1, RDS_OFFSET_Y - 3 + 1, 152, 26, 4, TH.menu_bg);
  spr.setTextDatum(TC_DATUM);
  spr.setTextColor(color ? color : TH.menu_item);
  spr.drawString(text, RDS_OFFSET_X + 5, RDS_OFFSET_Y - 2, FONT_LARGE);
  spr.drawRoundRect(RDS_OFFSET_X - 72, RDS_OFFSET_Y - 3, 154, 28, 4, TH.menu_border);
}

//
// Show overlay message in large letters
//
void drawMessage(const char *msg)
{
  if(sleepOn()) return;

  drawZoomedMenu(msg, true);
  spr.pushSprite(0, 0);
}

//
// Draw band and mode indicators
//
//
// Draw radio text
//
//
// Draw frequency
//
//
// Draw tuner scale
//
//
// Draw S-meter
//
//
// One RSSI/SNR row, left aligned: the label, a 5 px gap, a two-cell value and
// a 60 x 2 px bar underneath. The letters are drawn one by one, each advancing
// 2 px less than its own glyph width, so they sit tight; the bar starts under
// the first letter. One unit of the reading lights one pixel of the bar.
//
//
// Draw RSSI and SNR in the corner one pixel above the scale
//
//
// Draw stereo indicator
//
//
// Draw RDS station name (also CB channel, etc)
//
//
// Draw long (EIBI) station name
//
//
// Draw scan graphs
//
//
// Draw screen according to given command
//
void drawScreen()
{
  if(sleepOn()) return;
  netShareDbgMark(160);

  // 临时热点配网页：整屏接管。它只跟"临时热点会话"走——会话一结束就收页，
  // 不看别的东西，免得影响其它 Wi-Fi 模式下的界面。
  if(apInfoShowing())
  {
    if(!netTempActive())
      apInfoHide();
    else
    {
      drawFirstBoot(true);
      return;
    }
  }

  // Clear screen buffer
  spr.fillSprite(TH.bg);

  // About screen is a special case
  if(currentCmd==CMD_ABOUT)
  {
    drawAbout();
    return;
  }

  // 网络播放 has its own full-screen desktop, outside the radio layouts.
  // Every source (station list, file browser, now playing) is rendered inside
  // the desktop's right pane, so the two-column layout never goes away.
  if(currentCmd==CMD_NETPLAY)
  {
    // R188F 分段计时：只在慢帧（>150ms）打一行，定位 500 ms 到底花在哪段。
    // 正常帧只有 3 次 millis()，开销可忽略；release 下用 sysLog 才可见。
    const uint32_t seg0 = millis();
    drawNetPlayDesktop();
    const uint32_t seg1 = millis();
    // The hold-menu overlays the desktop.
    if(netPlayerMenuActive()) drawNetPlayerMenu();
    // 音量 / 熄屏 / 休眠 value box, on top of the sheet.
    drawNetValueBox();
    // 软重启确认框盖在最上面（两个入口共用，见 Menu.cpp）。
    rebootAskDraw();
    const uint32_t seg2 = millis();
    spr.pushSprite(0, 0);
    const uint32_t seg3 = millis();
    if(seg3 - seg0 > 150)
      sysLog("dbg", "R188F seg desk=%u overlay=%u push=%u total=%u",
             (unsigned)(seg1 - seg0), (unsigned)(seg2 - seg1),
             (unsigned)(seg3 - seg2), (unsigned)(seg3 - seg0));
    return;
  }

  // 使用说明 is a first-level menu item and a full-page document: it replaces
  // the radio layout completely, so nothing of the receiver may show around it.
  if(currentCmd==CMD_HELP)
  {
    spr.pushSprite(0, 0);
    return;
  }


  // 软重启确认框（收音机侧的入口：主菜单 → 软重启）。
  rebootAskDraw();

  spr.pushSprite(0, 0);
}
