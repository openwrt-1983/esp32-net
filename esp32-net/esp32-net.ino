// =================================
// 修改前必读
// =================================
// 本工程所有改动必须遵守 esp32-net/实施规划.md（问题台账/实时规划）：
//   1) 先把要改的问题登记进去（编号、现象、验收标准），再动手；
//   2) 一次只改一条，改完问用户「第 N 条解决了吗？」；
//   3) 只有用户明确说“解决了”才能标记为已解决；
//   4) 文末「已否决的方案」不得重做；
//   5) 默认只编 16M（./build.sh 16M），只有用户明确说「全部编译 /
//      8M 也要」才编 8M；编译默认增量，clean 才全量；
//   6) 只向桌面 ~/Desktop 和归档 /mnt/sdc1/xz/ats 复制 16M 整片固件
//      （带 -b<N> 后缀），8M 一律不复制；
//   7) 桌面旧固件用 rm -f 直接永久删除，禁止进回收站；归档旧版不删。
// 任何 AI 或人接手本工程，先读该文档 + 规则清单再改代码。

// =================================
// INCLUDE FILES
// =================================
// build-tag b239

#include "Common.h"
#include <Wire.h>
#include "Rotary.h"
#include "Button.h"
#include "Menu.h"
#include "Draw.h"
#include "Storage.h"
#include "Themes.h"
#include "Utils.h"
#include "Remote.h"
#include "BleMode.h"
#include "TcpMode.h"
#include "Splash.h"
#include "Web.h"
#include "NetRadio.h"
#include "NetShare.h"
#include "SysLog.h"
#include <WiFi.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/portmacro.h>
#include <stdlib.h>

// =================================
// 崩溃定位钩子（R104）
// =================================
// Arduino 核心已经用 --wrap 接管了 esp_panic_handler，并对外提供
// set_arduino_panic_handler()。用它注册回调：panic 时把 PC、调用链前两级、
// 两个阶段标记写进 RTC 内存（掉电才清，panic 重启后仍在），下次 boot 行打出。
// 回调里只做赋值，不分配、不打印（panic 时堆和串口都不可靠）。
#define PANIC_SNAP_MAGIC 0x504E4331u   // 'PNC1'
RTC_NOINIT_ATTR static uint32_t panicSnapMagic;
RTC_NOINIT_ATTR static uint32_t panicSnapPc;
RTC_NOINIT_ATTR static uint32_t panicSnapCaller;
RTC_NOINIT_ATTR static uint32_t panicSnapCaller2;
RTC_NOINIT_ATTR static int32_t  panicSnapCore;
RTC_NOINIT_ATTR static uint32_t panicSnapSegA;
RTC_NOINIT_ATTR static uint32_t panicSnapSegB;

static void onPanic(arduino_panic_info_t *info, void *arg)
{
  (void)arg;
  panicSnapPc  = info ? (uint32_t)(uintptr_t)info->pc : 0;
  panicSnapCaller  = (info && info->backtrace_len > 0) ? info->backtrace[0] : 0;
  panicSnapCaller2 = (info && info->backtrace_len > 1) ? info->backtrace[1] : 0;
  panicSnapCore = info ? info->core : -1;
  panicSnapSegA = netShareDbgLast();
  panicSnapSegB = netShareDbg2();
  panicSnapMagic = PANIC_SNAP_MAGIC;
}
#include <time.h>

// 收音机芯片 and UI
#define MIN_ELAPSED_TIME         5  // 300
#define MIN_ELAPSED_RSSI_TIME  200  // RSSI check uses IN_ELAPSED_RSSI_TIME * 6 = 1.2s
#define ELAPSED_COMMAND      10000  // time to turn off the last command controlled by encoder. Time to goes back to the VFO control // G8PTN: Increased time and corrected comment
#define DEFAULT_VOLUME          22  // 电波收音机音量默认值；网络播放音量另存 /netradio.cfg，互不影响
#define DEFAULT_SLEEP            0  // Default sleep interval, range = 0 (off) to 255 in steps of 5
#define RDS_CHECK_TIME         250  // Increased from 90
#define SCHEDULE_CHECK_TIME   2000  // How often to identify the same frequency (ms)
#define RESET_HOLD_TIME       2500  // Encoder hold at power on before a factory reset starts

// =================================
// CONSTANTS AND VARIABLES
// =================================

int8_t agcIdx = 0;
uint8_t disableAgc = 0;
int8_t agcNdx = 0;
int8_t softMuteMaxAttIdx = 4;

volatile bool seekStop = false; // G8PTN: Added flag to abort seeking on rotary encoder detection
bool pushAndRotate = false;   // Combined physical/BLE gesture state for the display

long elapsedRSSI = millis();
long elapsedButton = millis();

long lastStrengthCheck = millis();
long lastRDSCheck = millis();
long lastScheduleCheck = millis();

long elapsedCommand = millis();
volatile int16_t encoderCount = 0;
volatile int16_t encoderCountAccel = 0;
uint32_t currentFrequency;

// AGC/ATTN index per mode (FM/AM/SSB)
int8_t FmAgcIdx = 0;                    // Default FM  AGGON  : Range = 0 to 37, 0 = AGCON, 1 - 27 = ATTN 0 to 26
int8_t AmAgcIdx = 0;                    // Default AM  AGCON  : Range = 0 to 37, 0 = AGCON, 1 - 37 = ATTN 0 to 36
int8_t SsbAgcIdx = 0;                   // Default SSB AGCON  : Range = 0 to 1,  0 = AGCON,      1 = ATTN 0

// AVC index per mode (AM/SSB)
int8_t AmAvcIdx = 48;                   // Default AM  = 48 (as per AN332), range = 12 to 90 in steps of 2
int8_t SsbAvcIdx = 48;                  // Default SSB = 48, range = 12 to 90 in steps of 2
bool ssbAvcHold = false;                // Temporary; cleared when the band/mode is reinitialized

// SoftMute index per mode (AM/SSB)
int8_t AmSoftMuteIdx = 4;               // Default AM  = 4, range = 0 to 32
int8_t SsbSoftMuteIdx = 4;              // Default SSB = 4, range = 0 to 32

// Menu options
uint8_t volume = DEFAULT_VOLUME;        // Volume, range = 0 (muted) - 63
uint8_t currentSquelch[4] = {0};        // Squelch per mode: lower 7 bits = threshold, high bit selects SNR (1) vs RSSI (0)
uint8_t FmRegionIdx = 0;                // FM Region

uint16_t currentBrt = 130;              // Display brightness, range = 10 to 255 in steps of 5
uint16_t currentSleep = DEFAULT_SLEEP;  // Display sleep timeout, range = 0 to 255 in steps of 5
long elapsedSleep = millis();           // Display sleep timer
bool zoomMenu = true;                   // Display zoomed menu item
int8_t scrollDirection = -1;            // Menu scroll direction (default: down arrow)
#if defined(LILYGO_SI473X)
bool encoderHalfStep = true;             // T-Embed defaults to half-step decoding
#else
// Standard hardware ships a 30-detent / 15-pulse encoder: half-step decoding
// produces exactly one count per mechanical detent.
bool encoderHalfStep = true;             // Standard hardware defaults to half-step decoding
#endif

// Background screen refresh
uint32_t background_timer = millis();   // Background screen refresh timer.

//
// Current parameters
//
uint16_t currentCmd  = CMD_NONE;
uint8_t  currentMode = FM;

// RTC 里记住“上次崩溃时在哪个界面”：1 = 网络播放，0 = 收音机。正常上电会
// 被 magic 校验重置；崩溃/看门狗复位时保留，用来决定重启后回到哪一页。
RTC_NOINIT_ATTR static uint32_t rtcScreenMagic;
RTC_NOINIT_ATTR static uint32_t rtcScreenNetplay;
#define RTC_SCREEN_MAGIC 0x4E505331ul

uint8_t  rssi = 0;
uint8_t  snr  = 0;

//
// Devices
//
Rotary encoder  = Rotary(ENCODER_PIN_B, ENCODER_PIN_A, encoderHalfStep);
ButtonTracker pb1 = ButtonTracker();

// 按键采样（10ms 定时器）: debouncing inside loop() missed whole presses while
// a frame took longer than the press (long marquee redraw; /log showed a raw
// GPIO edge with no 按下). The timer samples the pin at a fixed rate and latches
// the edges; loop() only consumes them, so a slow frame cannot swallow a click.
static portMUX_TYPE btnMux = portMUX_INITIALIZER_UNLOCKED;
static volatile bool btnDownNow = false;
static volatile bool btnClickEv = false;
static volatile bool btnShortEv = false;
static volatile uint32_t btnDownAt = 0;
static bool btnWasDown = false;
// R190: set the instant a detent wakes the panel while the button is still
// physically held. That press is a wake gesture; its release must not become a
// click/short command. Cleared on the up edge (or a timeout for a stuck pad),
// so it is bound to one physical press and can never swallow the next one.
static volatile bool wakePressActive = false;
static uint32_t wakePressAt = 0;
// R190 第六次修复: after the wake press is released, the debounced ButtonTracker
// still needs up to 50 ms (one 10 ms sample past DEBOUNCE_INTERVAL) to emit the
// click from that release. Keep swallowing clicks for that settling window so
// the release can never land as a command after wakePressActive is cleared.
// Set ONLY on the real GPIO release edge; never armed by a timer, so it cannot
// be cleared while the user still holds the knob (that was the fifth fix's bug).
static volatile uint32_t wakeClickMuteUntil = 0;
// R190 第七次修复: loop() has a 3 s safety timeout that clears wakePressActive
// while the knob may STILL be physically held. In that case the sixth fix never
// armed wakeClickMuteUntil (it was armed only when wakePressActive was still
// set), so the eventual release click leaked through as a command. This arm is
// set together with the wake mark and cleared ONLY on the real GPIO release
// edge -- the 3 s timeout deliberately does not touch it -- so a long hold
// keeps its release muted no matter how long the user holds the knob.
static volatile bool wakeReleaseArmed = false;

// Mark the physically held press as a wake gesture. Used by every wake path
// (main-loop detent and the CPU-off self-wake inside cpuOffSleepEnter), so the
// sampler drops the release click no matter which code path noticed the wake.
void wakePressMark()
{
  portENTER_CRITICAL(&btnMux);
  wakePressActive = true;
  wakeReleaseArmed = true;
  wakePressAt = millis();
  portEXIT_CRITICAL(&btnMux);
}

static void buttonPollCb(void *)
{
  // R190 第六次修复: read the RAW pin, not the debounced state. On wake the
  // tracker was just reset (Utils.cpp:1068), so its debounced isPressed stays
  // false for the first 50 ms even while the knob is physically held down.
  // Using that stale flag here cleared wakePressActive before the release
  // click was even generated, so every earlier fix leaked one click. The raw
  // pin is authoritative for "is the wake gesture still in progress".
  const bool rawPressed = digitalRead(ENCODER_PUSH_BUTTON) == LOW;
  const ButtonTracker::State st = pb1.update(rawPressed);
  portENTER_CRITICAL(&btnMux);
  if(st.isPressed && !btnWasDown) btnDownAt = millis();
  btnWasDown = st.isPressed;
  btnDownNow = st.isPressed;
  // Capture the mute state BEFORE arming/clearing it on the release edge: the
  // release tick is when the debounced tracker finally reports wasClicked,
  // and that click must be dropped. Clearing first would let it through.
  const bool droppingWakeRelease =
      wakePressActive ||
      (wakeClickMuteUntil && (int32_t)(millis() - wakeClickMuteUntil) < 0);
  // Only a genuine GPIO release ends the wake gesture. Do NOT use st.isPressed
  // here (debounce lag): that is exactly what made fix #5 fail.
  // Use wakeReleaseArmed, NOT wakePressActive: loop()'s 3 s timeout clears the
  // latter while the knob is still held, which would skip arming the settle
  // window and leak the eventual release click (the sixth fix's gap).
  if(!rawPressed && wakeReleaseArmed)
  {
    wakeReleaseArmed = false;
    // Arm the settle window on the real release edge. Covers the tracker's
    // 50 ms debounce so a click generated after the flag cleared is still
    // swallowed. 80 ms is short enough not to eat the user's next real click.
    wakeClickMuteUntil = millis() + 80;
    if(wakePressActive) wakePressActive = false;
  }
  if(!droppingWakeRelease)
  {
    if(st.wasClicked) btnClickEv = true;
    if(st.wasShortPressed) btnShortEv = true;
  }
  portEXIT_CRITICAL(&btnMux);
  // R190 诊断（临时）：每个 click/short 的产生时刻与标记状态。evt 出现在
  // 唤醒时间线附近且 wakeFlag=0 即为漏网的误点击来源；定位后删除。
  if(st.wasClicked || st.wasShortPressed)
    sysLog("btn", "evt click=%d short=%d wakeFlag=%d",
           st.wasClicked, st.wasShortPressed, droppingWakeRelease);
}
LGFX tft;
ScaledSprite spr(&tft);

// The Ka-Radio32 board ties the LCD backlight LED to 3V3; there is no GPIO to
// dim it. Keep one helper so the rest of the brightness code stays portable.
static void lcdBacklightWrite(uint8_t value)
{
#if defined(KARADIO32_4M_NOPSRAM) && PIN_LCD_BL < 0
  (void)value;
#else
  ledcWrite(PIN_LCD_BL, value);
#endif
}
//
// Hardware initialization and setup
//
// Build fingerprint printed by /log. The sketch is regenerated and compiled on
// every build, so this string changes with each firmware image even when only a
// library file was edited (__TIME__ in Web.cpp would not).
const char *fwBuildStamp()
{
  // The trailing tag is bumped on every build so the sketch file content always
  // changes: arduino-cli caches by content, and without it the stamp would stay
  // at the previous build's time. Date/time follow the Chinese format:
  // 2026-11-22 21:02:14 (YYYY-MM-DD, 24 h).
  static char stamp[48] = {0};
  if(!stamp[0])
  {
    static const char months[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char *d = __DATE__;                     // "Nov 22 2026"
    int mon = 1;
    for(int i = 0; i < 12; i++)
      if(strncmp(d, months + i * 3, 3) == 0) { mon = i + 1; break; }
    snprintf(stamp, sizeof(stamp), "esp32-net %04d-%02d-%02d %s",
             atoi(d + 7), mon, atoi(d + 4), __TIME__);
  }
  return stamp;
}

// 界面绘制（中文字库 + 全屏 sprite + String 临时对象）在 Arduino 默认的 8 KB
// 主循环栈上余量很小，WebDAV 浏览页是最深的绘制路径，会把栈打穿（表现为点进
// 目录就 panic，日志停在某个阶段号上）。把主循环栈提到 16 KB。
SET_LOOP_TASK_STACK_SIZE(16384);

void setup()
{
  // Keep the C library clock in UTC; display offsets are applied separately.
  setenv("TZ", "UTC0", 1);
  tzset();

  // Enable serial port
  Serial.begin(115200);
  Serial.printf("\n[boot] reset reason: %s (%d)\n", resetReasonAscii(),
                (int)esp_reset_reason());
  // First line of every boot: proves the log buffer works and leaves a marker
  // in the RTC ring, so a later crash always has at least this entry.
  sysLog("boot", "启动 复位=%s 段%u/%u", resetReasonAscii(),
         (unsigned)netShareDbgLast(), (unsigned)netShareDbg2());
  // 上一次是 panic 就把崩溃现场写出来（写进 RTC 日志环，重启后不会丢）。
  // 段A=主循环阶段，段B=后台浏览任务阶段（200 进入 / 201 换表前 / 203 free 前 /
  // 205 http.end 前 / 207 写缓存前）。
  if(panicSnapMagic == PANIC_SNAP_MAGIC)
  {
    sysLog("boot", "崩点 核%d PC0x%08X 调用0x%08X/0x%08X 段A%u 段B%u",
           (int)panicSnapCore, (unsigned)panicSnapPc,
           (unsigned)panicSnapCaller, (unsigned)panicSnapCaller2,
           (unsigned)panicSnapSegA, (unsigned)panicSnapSegB);
    panicSnapMagic = 0;
  }
  set_arduino_panic_handler(onPanic, nullptr);
  // RTC 界面记忆：magic 不对（冷启动的随机值）就重置为“收音机”。
  if(rtcScreenMagic != RTC_SCREEN_MAGIC)
  {
    rtcScreenMagic = RTC_SCREEN_MAGIC;
    rtcScreenNetplay = 0;
  }
  // Encoder pins. Enable internal pull-ups
  pinMode(ENCODER_PUSH_BUTTON, INPUT_PULLUP);
  pinMode(ENCODER_PIN_A, INPUT_PULLUP);
  pinMode(ENCODER_PIN_B, INPUT_PULLUP);

  // Back from long press standby: release the holds that kept the supply rails
  // low. The rest of the wake handling waits until the rails are defined again.
  bool standbyWake = standbyWoke();


  // The line below may be necessary to setup I2C pins on ESP32
  Wire.begin(ESP32_I2C_SDA, ESP32_I2C_SCL);

  // TFT display brightness control (PWM)
  // Note: At brightness levels below 100%, switching from the PWM may cause power spikes and/or RFI
#if PIN_LCD_BL >= 0
  ledcAttach(PIN_LCD_BL, 20000, 8);  // Pin assignment, 20kHz, 8-bit: fully above the audible range
  lcdBacklightWrite(0);              // Default value 0%
#endif

  // TFT display setup
  tft.init();
#if defined(KARADIO32_4M_NOPSRAM)
  tft.setRotation(1);   // 80x160 panel -> 160x80 landscape
#else
  tft.setRotation(3);
#endif

  tft.fillScreen(TH.bg);
#if defined(KARADIO32_4M_NOPSRAM)
  spr.setPsram(false);  // no external RAM on the target board
#else
  spr.setPsram(true);
#endif
  spr.setColorDepth(16);
  spr.createSprite(DISPLAY_WIDTH, DISPLAY_HEIGHT);
  spr.setTextDatum(MC_DATUM);
  spr.setFont(&lgfx::fonts::Orbitron_Light_24);
  spr.setTextColor(TH.text, TH.bg);

  // Factory reset: the encoder button is held down at power on. The press has
  // to survive RESET_HOLD_TIME with a countdown on screen, because a finger
  // resting on the knob while the battery is inserted would otherwise wipe
  // every setting *and* format LittleFS (network-radio config, splash image, DSP
  // patches) on a plain power-up. Releasing early cancels and boots normally.
  // A standby wake arrives with the button down as well; that press is the
  // wake gesture, not a reset request.
  //
  // The gesture is only offered on a genuine power-on. After a watchdog or
  // panic reboot the finger that is still holding the knob (it woke the unit
  // moments before the crash) would sit on this prompt for as long as it stays
  // down, and one crash loop would then wipe every stored setting -- which is
  // exactly what happened while the "CPU off" wake path was still resetting
  // the chip. Any other reset reason boots with the stored settings; the
  // factory reset remains available by holding the button across a power
  // cycle, as documented.
  if(!standbyWake && esp_reset_reason() == ESP_RST_POWERON && digitalRead(ENCODER_PUSH_BUTTON)==LOW)
  {
    lcdBacklightWrite( 255);       // Default value 255 = 100%
    tft.setTextSize(2);
    tft.setTextColor(TH.text, TH.bg);
    tft.println(getVersion(true));
    tft.println();

    int16_t countdownY = tft.getCursorY();
    tft.setTextSize(1);

    uint32_t holdStart = millis();
    bool confirmed = true;
    while(millis() - holdStart < RESET_HOLD_TIME)
    {
      if(digitalRead(ENCODER_PUSH_BUTTON) != LOW)
      {
        confirmed = false;
        break;
      }
      unsigned left = (RESET_HOLD_TIME - (millis() - holdStart) + 999) / 1000;
      tft.setCursor(0, countdownY);
      tft.setTextColor(TH.text_warn, TH.bg);
      tft.printf("Hold to reset: %us  ", left);
      delay(50);
    }

    if(confirmed)
    {
      nvsErase();
      diskInit(true);

      tft.setCursor(0, countdownY);
      tft.setTextSize(2);
      tft.setTextColor(TH.text_warn, TH.bg);
      tft.print("Resetting Preferences");
    }
    else
    {
      // Released in time: nothing was touched, boot with the stored settings.
      tft.setCursor(0, countdownY);
      tft.setTextColor(TH.text_warn, TH.bg);
      tft.print("Reset canceled.                ");
    }

    // Swallow the release so it is not seen as a click later, but never hang
    // here: a stuck key must not leave the unit on this screen forever.
    uint32_t released = millis();
    while(digitalRead(ENCODER_PUSH_BUTTON) == LOW && (uint32_t)(millis() - released) < 3000) delay(100);
  }

  // Initialize flash file system
  diskInit();

#if !defined(KARADIO32_4M_NOPSRAM)
  // Original PSRAM boards must have PSRAM; without it the UI/audio buffers
  // cannot work, so stop with a visible warning. The 4M target is deliberately
  // built without PSRAM (all buffers are sized for internal RAM), so skipping
  // this check is what lets the AP and the network player start at all.
  if(!ESP.getPsramSize()) {
    lcdBacklightWrite( 255);       // Default value 255 = 100%
    tft.setTextSize(2);
    tft.setTextColor(TH.text_warn, TH.bg);
    tft.println("PSRAM not detected");
#ifdef CONFIG_SPIRAM_MODE_OCT
    tft.println("(try the QSPI f/w version)");
#else
    tft.println("(try the OSPI f/w version)");
#endif
  while(1);
  }
#endif

  if(!prefsLoad(SAVE_SETTINGS|SAVE_VERIFY))
  {
    // Save default preferences
    prefsSave(SAVE_SETTINGS);
    // First-boot provisioning: open the AP hotspot right away so a phone can
    // reach the web config page from this screen (60 s without a client
    // closes it again; reopen with 设置 → Wi-Fi → 临时热点).
    netOpenAP();
    netRadioInit();
    lcdBacklightWrite( currentBrt);
    drawFirstBoot();
    // Wait for an encoder click. The AP web page is live on this screen, so
    // keep the main-loop work running here: a config restore queued by the
    // page is applied by webTick() on this task, otherwise it would time out
    // with "设备忙" while this loop spins without ever servicing it.
    // 首次开机等同于点一次 设置→Wi-Fi→临时热点：同一套热点会话和配网页。
    // 热点看门狗结束会话（90 秒无连接，或网页写入配置后切换模式）时退出，
    // setup 继续走完，由 drawScreen() 画回收音机界面；中途按键也可提前进入。
    while(digitalRead(ENCODER_PUSH_BUTTON)!=LOW && netTempActive())
    {
      webTick();
      netTickTime();
      delay(10);
    }
    while(digitalRead(ENCODER_PUSH_BUTTON)==LOW) delay(10);
  }


  // Draw display for the first time
  // A standby wake goes straight to the receiver screen: the user is holding
  // the knob and expects the radio, not a three second splash.
  if(!standbyWake && splashDraw())
  {
    lcdBacklightWrite( currentBrt);
    delay(3000);
  }
  drawScreen();
  lcdBacklightWrite( currentBrt);

  // Interrupt actions for Rotary encoder
  // Note: Moved to end of setup to avoid inital interrupt actions
  // ICACHE_RAM_ATTR void rotaryEncoder(); see rotaryEncoder implementation below.
  attachInterrupt(digitalPinToInterrupt(ENCODER_PIN_A), rotaryEncoder, CHANGE);
  attachInterrupt(digitalPinToInterrupt(ENCODER_PIN_B), rotaryEncoder, CHANGE);

  // Connect WiFi, if necessary
  netInit(wifiModeIdx);

  // Lower Wi-Fi TX power: full-power TX bursts couple into the audio path
  // (supply ripple + RF) and make the amp crackle. 13 dBm is plenty for a
  // home LAN and noticeably calmer on the speaker.
  WiFi.setTxPower(WIFI_POWER_13dBm);

  // Network radio playlist and player task
  netRadioInit();

  // 崩溃 / 看门狗重启，以及两个「软重启」确认框：回到重启前所属界面。
  // 必须放在 netRadioInit() 之后：netPlayEnterStart() 会加载播放列表并启动
  // 播放器任务，配置还没读就进去会出问题。
  if(!standbyWake)
  {
    const esp_reset_reason_t rr = esp_reset_reason();
    const bool crashed = (rr == ESP_RST_PANIC || rr == ESP_RST_INT_WDT ||
                          rr == ESP_RST_TASK_WDT || rr == ESP_RST_WDT ||
                          rr == ESP_RST_CPU_LOCKUP);
    const bool softReturnNetplay = rebootReturnToNetplay();
    if((crashed && rtcScreenNetplay) || softReturnNetplay)
    {
      currentCmd = CMD_NETPLAY;
      netPlayEnterStart();
      drawScreen();
    }
  }

  // Start Bluetooth LE, if necessary
  bleInit(bleModeIdx);

  // The button that woke the unit is usually still down. Wait for the release
  // and clear the tracker, so it does not arrive as a click on the first pass
  // of the main loop. Bounded: "CPU off" can be woken by a detent with the
  // button untouched, and a pad that never comes up must not park setup() here.
  if(standbyWake)
  {
    uint32_t started = millis();
    while(digitalRead(ENCODER_PUSH_BUTTON) == LOW && millis() - started < 3000) delay(10);
    pb1.reset();
  }
}


// Called from the encoder interrupt, so it must live in RAM as well: a level
// change that arrives while the flash cache is disabled (NVS or LittleFS write,
// OTA) would otherwise call into unmapped code and crash.
ICACHE_RAM_ATTR int16_t accelerateEncoder(int8_t dir)
{
  const uint32_t speedThresholds[] = {350, 60, 45, 35, 25}; // ms between clicks
  const uint16_t accelFactors[] =      {1,  2,  4,  8, 16}; // corresponding multipliers
  static uint32_t lastEncoderTime = 0;
  static uint32_t lastSpeed = speedThresholds[0];
  static uint16_t lastAccelFactor = accelFactors[0];
  static int8_t lastEncoderDir = 0;

  uint32_t currentTime = millis();
  lastSpeed = ((currentTime - lastEncoderTime) * 7 + lastSpeed * 3) / 10;

  // Reset acceleration on timeout or direction change
  if (lastSpeed > speedThresholds[0] || lastEncoderDir != dir) {
    lastSpeed = speedThresholds[0];
    lastAccelFactor = accelFactors[0];
  } else {
    // Lookup acceleration factor
    for (int8_t i = LAST_ITEM(speedThresholds); i >= 0; i--) {
      if (lastSpeed <= speedThresholds[i] && lastAccelFactor < accelFactors[i]) {
        lastAccelFactor = accelFactors[i];
        break;
      }
    }
  }
  lastEncoderTime = currentTime;
  lastEncoderDir = dir;

  // Apply acceleration with direction
  return(dir * lastAccelFactor);
}

//
// Reads encoder via interrupt
// Uses Rotary.h and Rotary.cpp implementation to process encoder via
// interrupt. If you do not add ICACHE_RAM_ATTR declaration, the system
// will reboot during attachInterrupt call. The ICACHE_RAM_ATTR macro
// places this function into RAM.
//
ICACHE_RAM_ATTR void rotaryEncoder()
{
  // Rotary encoder events
  uint8_t encoderStatus = encoder.process();
  if(encoderStatus)
  {
    int8_t delta = encoderStatus==DIR_CW? 1 : -1;
    // 机械回弹过滤：EC11 过档时弹簧会过头再弹回，解出来是 2~3 个反向步
    // （半档模式一个档位就发两次，加倍）。反向且距上一步 <80 ms 的整段
    // 都丢掉，直到安静 80 ms 才认；否则往上旋会突然往回蹦两三格。
    static uint32_t lastStepMs = 0;
    static int8_t lastStepDir = 0;
    const uint32_t nowMs = millis();
    if(lastStepDir && delta != lastStepDir &&
       (uint32_t)(nowMs - lastStepMs) < 80)
      return;
    lastStepMs = nowMs;
    lastStepDir = delta;
    int16_t accelDelta = accelerateEncoder(delta);

    // Do not accumulate too many encoder steps if event loop doesn't consume them
    if(abs(encoderCount) < 5)
    {
      encoderCount += delta;
      encoderCountAccel += accelDelta;
    }

    // Reset the seek flag
    seekStop = true;
  }
}

void setEncoderHalfStep(bool enabled)
{
  noInterrupts();
  encoder.setHalfStep(enabled);
  encoderHalfStep = enabled;
  encoderCount = 0;
  encoderCountAccel = 0;
  interrupts();
}

uint32_t consumeEncoderCounts()
{
  int16_t encCount, encCountAccel;
  noInterrupts();
  encCount = encoderCount;
  encCountAccel = encoderCountAccel;
  encoderCount = 0;
  encoderCountAccel = 0;
  interrupts();
  return ((uint32_t)encCountAccel << 16) | ((uint16_t)encCount & 0xFFFF);
}

// Select the nearest point on the 28 kHz SSB tuning grid within the band.
// Return receiver units: 10 kHz for FM, 1 kHz for AM/SSB.
//
// Switch radio to given band
//
//
// Tune to a frequency in Hz. SSB uses a fixed tuning grid and a derived BFO.
//
// This function is called by blocking operations that need a lightweight abort check.
bool consumeAbortPending()
{
  if(seekStop)
  {
    seekStop = false;
    return true;
  }
  if(bleConsumeAbortPending(bleModeIdx)) return true;
  if(serialConsumeAbortPending(usbModeIdx)) return true;
  if(tcpConsumeAbortPending(tcpModeIdx)) return true;

  // Checking isPressed without debouncing because this helper is used from
  // blocking operations that do not run the normal event loop often enough.
  // (Raw pin: the 10ms timer owns the ButtonTracker now.)
  if(digitalRead(ENCODER_PUSH_BUTTON) == LOW)
  {
    // Wait till the button is released, otherwise the main loop will register a click
    while(digitalRead(ENCODER_PUSH_BUTTON) == LOW)
      delay(100);
    return true;
  }

  return false;
}

// This function is called by the seek function process.
//
// Handle encoder rotation in seek mode
//
//
// Handle tuning
//
//
// Rotate digit
//
// Shared by the physical encoder, BLE HID, and ad hoc R/r commands.
bool handleRotation(int16_t enc, int16_t accelerated, bool pressed)
{
  if(!enc) return false;
  // In Bluetooth standby or CPU sleep (which keeps BLE alive) any input
  // wakes the receiver and is processed. Locked and "CPU off" sleep accept no
  // command while the panel is dark: on those the detent only wakes the unit,
  // and the main loop has already consumed it by the time we get here.
  if(sleepOn() && sleepKeepsBle()) sleepOn(false);
  else if(sleepOn()) return false;
  bool changed = false;
  // 软重启确认框是模态的：转动只在「确定 / 取消」之间切换。
  if(rebootAskActive())
  {
    rebootAskRotate(enc);
    return(true);
  }
  if(pressed)
  {
    switch(currentCmd)
    {
      case CMD_NONE:
        currentCmd = CMD_FREQ;
        changed = true;
        break;
      case CMD_FREQ:
        doSelectDigit(enc);
        changed = true;
        break;
      case CMD_SEEK:
        prefsRequestSave(SAVE_CUR_BAND);
        break;
    }
  }
  else
  {
    switch(currentCmd)
    {
      case CMD_NONE:
      case CMD_SCAN:
        prefsRequestSave(SAVE_CUR_BAND);
        break;
      case CMD_FREQ:
        prefsRequestSave(SAVE_CUR_BAND);
        break;
      case CMD_SEEK:
        prefsRequestSave(SAVE_CUR_BAND);
        break;
      default:
        changed = doSideBar(currentCmd, enc, accelerated);
        break;
    }
  }
  // A turn of the encoder is user activity, wherever it comes from.
  touchActivity();
  return changed;
}

// Shared by the physical button, BLE HID, and ad hoc e/E commands.
bool handleClick(bool shortPress)
{
  // R190 诊断（临时）：click 进入分派时的睡眠态。唤醒后 sleep=0 即为误执行。
  sysLog("btn", "handleClick sleep=%d short=%d cmd=%d", sleepOn(), shortPress, currentCmd);
  touchActivity();
  if(sleepOn())
  {
    // Bluetooth standby and CPU sleep (which keeps BLE alive) wake on any
    // click so the app can control the receiver. "CPU off" never reaches this
    // point: its wake is handled inside sleepOn(), which blocks until the knob
    // is touched and consumes the gesture before returning.
    if(sleepKeepsBle()) sleepOn(false);
    // The display sleep timer blanked the panel: the listener is reaching for
    // the screen, not for a command, so the click only restores it.
    else if(currentSleep)
      sleepOn(false);
    // Encoder locked: while the panel is dark the unit accepts no command.
    else return false;
  }
  else if(apInfoShowing())
  {
    // 临时热点配网页: 点一下回收音机, 热点本身仍按自己的 90 秒看门狗继续.
    apInfoHide();
    return(true);
  }
  else if(!clickHandler(currentCmd, shortPress))
  {
    if(currentCmd != CMD_NONE)
      currentCmd = CMD_NONE;
    else
      currentCmd = shortPress ? CMD_VOLUME : CMD_MENU;
  }
  // Waking the display or loading schedules can take time.
  touchActivity();
  return true;
}

//
// Main event loop
//

// 网络播放 knob gestures: a quick click confirms at once (there is no
// double-click gesture), from 0.4 s a centred "←返回" prompt appears, a
// release before 1 s goes one step back, the prompt turns into "设置" at 1 s,
// and holding to 1.2 s opens the 设置 sheet.
static uint32_t netPressStart = 0;
static bool netHoldOpened = false;
static bool netSwallowRelease = false;
static uint8_t netHintMode = 0;       // 0 none, 1 "←返回", 2 "设置"
static bool netReleaseBack = false;   // this release means "one step back"
// The press began while the 熄屏 timer had the panel blanked: that whole
// gesture only wakes the screen, it must not also fire 设置 / 返回.
static bool netPressWasOff = false;
// This press already brought a blanked panel back (on the press itself). The
// release is swallowed so a wake click never doubles as a command.
static bool netPressWoke = false;
// 存储电台: a 0.3 s hold opens the popup menu to the right of the box; the release
// that follows is swallowed so it does not leave the memory view.
static uint32_t memPressStart = 0;
static bool memHoldOpened = false;
static bool memSwallowClick = false;

// 诊断（临时）: 主循环里哪个调用把整轮拖慢。R48 播放卡顿时靠它定位，
// 修完后连同调用点一起删除。阈值 200 ms（R74：120 ms 一秒刷 3~4 条，
// 会把换曲/断线等关键事件挤出 24 条日志环）。
static void probeSlow(const char *name, uint32_t t0)
{
  const uint32_t d = millis() - t0;
  if(d > 200) sysLog("dbg", "慢 %s %lums 栈%u", name, (unsigned long)d,
                     (unsigned)uxTaskGetStackHighWaterMark(nullptr));
}

void loop()
{
  netShareDbgMark(100);
  // Start the 10ms button sampler once, after setup() has initialised the pins.
  static bool btnPollStarted = false;
  if(!btnPollStarted)
  {
    btnPollStarted = true;
    esp_timer_create_args_t args = {};
    args.callback = &buttonPollCb;
    args.name = "btnpoll";
    esp_timer_handle_t h = nullptr;
    if(esp_timer_create(&args, &h) == ESP_OK) esp_timer_start_periodic(h, 10000);
  }
  // 只留主循环停顿诊断：超过 500 ms 说明有同步操作把主循环堵住了（R95：
  // 按键原始电平/按下/释放/松开那些临时日志已删，免得把 24 条日志环刷满）。
  {
    static uint32_t lastLoop = 0;
    const uint32_t nowMs = millis();
    if(lastLoop && (uint32_t)(nowMs - lastLoop) > 500)
      sysLog("dbg", "循环阻塞 %lums", (unsigned long)(nowMs - lastLoop));
    lastLoop = nowMs;
  }
  { uint32_t t = millis(); webScreenshotTick(); probeSlow("截图", t); }
  // The radio's power timers (关机定时 / 定时待机) belong to the radio
  // configuration. They must not fire while 网络播放 is on screen: that side
  // brings its own 熄屏/休眠 timers, and a radio timer firing here would cut the
  // stream. 睡眠定时 is paused the same way further down.
  if(currentCmd != CMD_NETPLAY)
  {
    offTimerTick();
    standbyTimerTick();
  }
  { uint32_t t = millis(); netRadioTick(); probeSlow("网播", t); }
  // 诊断心跳（临时）: one line every 5 s while a network source is active, so a
  // crash still leaves the state, position and heap right before it.
  if(netRadioState() != NETRADIO_IDLE)
  {
    static uint32_t hbAt = 0;
    if((uint32_t)(millis() - hbAt) >= 5000)
    {
      hbAt = millis();
      sysLog("hb", "态%d 位%lu/%lu 堆%uKB", (int)netRadioState(),
             (unsigned long)netRadioElapsed(),
             (unsigned long)netRadioDuration(),
             (unsigned)(ESP.getFreeHeap() / 1024));
    }
  }
  bool needRedraw = false;
  // 软重启确认框：打开即画一帧，之后每秒更新「取消」上的倒计时，5 秒自动关。
  if(rebootAskTick()) needRedraw = true;
  // The 网络播放 desktop refreshes itself when the player state changes.
  if(currentCmd == CMD_NETPLAY)
  {
    static uint32_t lastNetRadioSerial = 0;
    if(lastNetRadioSerial != netRadioStateSerial())
    {
      lastNetRadioSerial = netRadioStateSerial();
      needRedraw = true;
    }
    // The Samba/WebDAV browser refreshes on listing changes.
    static uint32_t lastShareSerial = 0;
    if(lastShareSerial != netShareSerial())
    {
      lastShareSerial = netShareSerial();
      needRedraw = true;
    }
    // 右上角 Wi-Fi 图标只在连接状态变化时补一帧，静止页面不做无谓重绘。
    static int8_t lastWifiStatus = -2;
    const int8_t wifiStatus = getWiFiStatus();
    if(lastWifiStatus != wifiStatus)
    {
      lastWifiStatus = wifiStatus;
      needRedraw = true;
    }
    // 异步目录读取完成:切页并重画（读取期间界面保持可操作）。
    if(netShareLoadingTick())
      needRedraw = true;
    // The hold-menu disappears on its own after five seconds without input.
    if(netPlayMenuTick())
      needRedraw = true;
    // 文件属性页的后台文件头探测完成:补上码率/音频/时长。
    if(mediaHeadTick())
      needRedraw = true;
    // 熄屏 / 休眠 countdowns of the hold menu.
    { uint32_t t = millis(); if(netPlayTimersTick()) needRedraw = true; probeSlow("定时", t); }
    // 后台拉完播客订阅:进节目列表（不再阻塞主循环）。
    if(netPlayPodcastTick())
      needRedraw = true;

    // 系统信息 / 运行日志页: refresh the live values twice a second.
    static uint32_t lastSysInfoAt = 0;
    if(netPlaySysInfoActive() && (uint32_t)(millis() - lastSysInfoAt) >= 500)
    {
      lastSysInfoAt = millis();
      needRedraw = true;
    }

    // The MP3-player style now-playing screen animates its spectrum bars and
    // moves the progress dot. Long station / file names scroll in the pane, so
    // those views get a faster frame as well (the scan itself runs rarely).
    static uint32_t lastPlayerAnim = 0;
    static uint32_t lastAnimCheck = 0;
    static bool animNeeded = false;
    if((uint32_t)(millis() - lastAnimCheck) >= 300)
    {
      lastAnimCheck = millis();
      animNeeded = netPlayNeedsAnimation();
    }
    const bool animUi = netPlayerUiActive() && !netPlayFailSheetActive();
    const uint32_t animMs = animUi ? 700 : 60;
    if((animUi || animNeeded) && !netPlayScreenOff() &&
       (uint32_t)(millis() - lastPlayerAnim) >= animMs)
    {
      lastPlayerAnim = millis();
      needRedraw = true;
    }
  }
  uint32_t encCounts = consumeEncoderCounts();
  int16_t encCount = (int16_t)(encCounts & 0xFFFF);
  int16_t encCountAccel = (int16_t)(encCounts >> 16);
  // Button snapshot: the 10ms timer owns the debouncing, loop() consumes the
  // latched events once (see buttonPollCb).
  ButtonTracker::State button;
  portENTER_CRITICAL(&btnMux);
  button.isPressed = btnDownNow;
  button.wasClicked = btnClickEv;
  button.wasShortPressed = btnShortEv;
  const uint32_t downAt = btnDownAt;
  btnClickEv = false;
  btnShortEv = false;
  portEXIT_CRITICAL(&btnMux);
  button.isLongPressed = button.isPressed && downAt &&
                         (uint32_t)(millis() - downAt) >= 2000;

  // R190 safety net: if a wake press was marked but its release edge was
  // missed (a jammed or bouncing pad), wakePressActive could otherwise swallow
  // every later click. Drop it after a bounded time; the sampler clears it on
  // the normal up edge long before this. NOTE: wakeReleaseArmed is deliberately
  // NOT cleared here -- if the knob is still held past 3 s, the eventual
  // release must still arm the 80 ms mute. The sampler clears that arm on the
  // real up edge, so a stuck pad cannot mute later presses forever.
  if(wakePressActive && (uint32_t)(millis() - wakePressAt) > 3000)
  {
    portENTER_CRITICAL(&btnMux);
    wakePressActive = false;
    portEXIT_CRITICAL(&btnMux);
  }

  // Physical wake policy. "BLE standby" is the only mode that still demands a
  // 2 s hold: there the receiver has been powered down and the audio path
  // muted, so a brush against the knob must not bring the radio back on.
  // Every other sleep mode (lock, unlocked, CPU sleep) wakes on the first
  // detent -- that is how the knob behaved before the hold-to-wake rule was
  // introduced, and it is what the display-only modes expect.
  // The detent that wakes the unit is consumed by the wake itself, so turning
  // the knob to wake it never retunes or changes the volume on the way in.
  if(encCount && sleepOn())
  {
    if(!sleepIsBleStandby())
    {
      // R190: this detent came from pressing the encoder to wake the panel.
      // The button is physically still down and its release (a fraction of a
      // second later) would be latched as a click and run as a command while
      // sleepOn() is already false. Mark the press as a wake gesture so the
      // sampler drops that release. Also clear any click/short latched earlier
      // in this same frame: it belongs to this same wake press.
      if(digitalRead(ENCODER_PUSH_BUTTON) == LOW)
      {
        wakePressMark();
        portENTER_CRITICAL(&btnMux);
        btnClickEv = false;
        btnShortEv = false;
        portEXIT_CRITICAL(&btnMux);
        button.wasClicked = false;
        button.wasShortPressed = false;
      }
      sleepOn(false);
      touchActivity();
      // Waking takes a couple hundred milliseconds (panel wake + full redraw).
      // Detents that arrive meanwhile belong to the wake gesture, not to a
      // tuning step, so drop them rather than replay them on the next pass.
      consumeEncoderCounts();
    }
    encCount = encCountAccel = 0;
  }
  // Keep gesture ownership separate: releasing one control must not clear
  // a held gesture on the other, or affect physical long-press handling.
  static bool physicalPushAndRotate = false;
  if(encCount && button.isPressed) physicalPushAndRotate = true;
  if(!button.isPressed) physicalPushAndRotate = false;

  // 网络播放: from 0.4 s of hold a centred "←返回" prompt is shown. Releasing
  // before 1 s then goes one step back (handled with the release below); at
  // 1 s the prompt turns into "设置", and holding to 1.2 s fires the
  // long-press action, the 设置 sheet. A release from 1 s on is swallowed so
  // it neither clicks nor closes the sheet.
  if(currentCmd == CMD_NETPLAY && button.isPressed)
  {
    if(!netPressStart)
    {
      netPressStart = millis();
      netSwallowRelease = false;
      netReleaseBack = false;
      netPressWasOff = netPlayScreenOff();
      netPressWoke = false;
      // 熄屏 by the 网络播放 timer: bring the panel back on the press itself.
      // Waiting for the release made a short click feel like "it did not wake";
      // this gesture is then only a wake, no hint and no command.
      if(netPressWasOff && !sleepOn())
      {
        netPressWoke = true;
        netPlayWakePanel();
        // A press usually emits one detent of mechanical jitter: that belongs
        // to the wake gesture, never to a menu step.
        consumeEncoderCounts();
        encCount = encCountAccel = 0;
        needRedraw = true;
      }
    }
    else
    {
      const uint32_t held = millis() - netPressStart;
      // One gesture per press: once the 设置 sheet has opened, the prompt must
      // not come back while the knob is still down. A new press is required.
      if(!netHoldOpened)
      {
        // R145：软重启确认框打开时不再弹「设置」，否则会盖在确认框上面。
        if(held >= 1200 && !netPressWasOff && !sleepOn() && !netPlayScreenOff() &&
           !rebootAskActive())
        {
          netPlayMenuOpen();
          netHoldOpened = true;
          netSwallowRelease = true;
          if(netHintMode)
          {
            netHintMode = 0;
            netPlayHoldHint(0);
          }
          needRedraw = true;
        }
        else if(held >= 1000 && netHintMode != 2 && !netPressWasOff &&
                !sleepOn() && !netPlayScreenOff())
        {
          netHintMode = 2;
          netSwallowRelease = true;
          netPlayHoldHint(2);
          needRedraw = true;
        }
        else if(netHintMode == 0 && held >= 400 && !netPressWasOff &&
                !sleepOn() && !netPlayScreenOff())
        {
          netHintMode = 1;
          // 搜索页有自己的短按提示：左侧「选择电台→」、右侧「←输入搜台」。
          const uint8_t searchHint = netPlaySearchHint();
          netPlayHoldHint(searchHint ? searchHint : 1);
          needRedraw = true;
        }
      }
    }
  }
  else if(!button.isPressed)
  {
    // Released after the "←返回" prompt came up but before the 1 s mark: that
    // release means "one step back". Any other release only takes the prompt
    // down (a 1 s+ hold is swallowed above).
    netReleaseBack = (netHintMode == 1);
    if(netHintMode)
    {
      netHintMode = 0;
      netPlayHoldHint(0);
      needRedraw = true;
    }
    netPressStart = 0;
    netHoldOpened = false;
    netPressWasOff = false;
  }

  // 存储电台: a 0.3 s hold opens the popup menu on the right of the box while the
  // knob is still down. The release is swallowed so it does not exit the view.
  if(currentCmd == CMD_MEMORY && button.isPressed)
  {
    if(!memPressStart)
    {
      memPressStart = millis();
      memHoldOpened = false;
      memSwallowClick = false;
    }
    else if(!memHoldOpened && (uint32_t)(millis() - memPressStart) >= 300)
    {
      memHoldOpened = true;
      memSwallowClick = true;
      needRedraw = true;
    }
  }
  else if(!button.isPressed)
  {
    memPressStart = 0;
    memHoldOpened = false;
  }

  if(encCount)
    needRedraw |= handleRotation(encCount, encCountAccel, button.isPressed);
  else if(!physicalPushAndRotate && button.isLongPressed)
  {
    // Wake up. If the configured sleep mode is "BLE standby", waking also
    // drops it back to CPU sleep: that mode is entered once on purpose, but
    // leaving it stored meant every later wake muted the radio and powered the
    // 收音机芯片 down. CPU sleep is the display-only state: screen off, radio still
    // playing, Bluetooth still reachable. A standby forced by the app or the
    // timer is one shot already (standbyForced), so it must not touch the
    // setting.
    if(sleepOn())
    {
      if(sleepModeIdx == SLEEP_BLE_KEEPALIVE) sleepWakeLight();
      else sleepOn(false);
      touchActivity();
    }
    else if(currentCmd == CMD_NETPLAY)
    {
      // 网络播放: a hold opens the 设置 sheet, it must never blank the
      // screen. The 1.2 s hold already opens it, but ButtonTracker reports
      // nothing at all for a release after 2 s, so the genuine long press has
      // to open it here as a fallback (a no-op when the sheet is already open).
      // A press that began on a panel blanked by the 熄屏 timer only wakes the
      // screen: opening the sheet there left a box on screen that the next
      // click could not close.
      if(netPressWasOff)
      {
        if(netPlayWakePanel()) needRedraw = true;
      }
      else
      {
        netPlayMenuOpen();
        needRedraw = true;
      }
    }
    else if(currentCmd == CMD_MEMORY)
    {
      // The 0.3 s hold already opened the 存储电台 popup; a longer hold must not
      // drop the unit into standby underneath it.
    }
    else if(currentCmd == CMD_HELP)
    {
      // 使用说明 is a plain document; a hold must not turn the receiver off.
    }
    else if(currentCmd == CMD_FREQENTRY)
    {
      // 输入频率 uses clicks for the keypad; a long hold must not sleep.
    }
    else
    {
      // A long press with the unit awake used to blank the screen. It now goes
      // to the lowest power state the hardware has: deep sleep with everything
      // shut down except the encoder button. The same press brings the unit
      // back, which is a full reset -- the receiver is set up again and the
      // audio returns with the stored band and volume. Never returns.
#if ENCODER_PUSH_BUTTON == 0
      // On boards where the encoder button doubles as BOOT, holding it at
      // reset enters the ROM download mode instead of running the firmware,
      // so it cannot be the wake source: keep the display-only sleep there.
      sleepOn(true);
#else
      standbySleepEnter();
#endif
    }
  }
  else if(!physicalPushAndRotate && (button.wasClicked || button.wasShortPressed))
  {
    if(currentCmd == CMD_NETPLAY && !sleepOn() && netPressWoke)
    {
      // The press itself already brought the blanked panel back: the release
      // is swallowed so a wake click never doubles as 设置 / 返回.
      netPressWoke = false;
      netReleaseBack = false;
      netSwallowRelease = false;
      needRedraw = true;
    }
    else if(currentCmd == CMD_NETPLAY && !sleepOn() && netPlayScreenOff())
    {
      // Fallback for a click that arrived without its press edge (BLE remote).
      netReleaseBack = false;
      netSwallowRelease = false;
      netPlayWakePanel();
      needRedraw = true;
    }
    // Only "BLE standby" ignores a short press here -- that mode is woken by
    // the 2 s hold above. In every other sleep mode a click wakes the unit
    // immediately: handleClick's sleep branch restores the panel and returns
    // before any menu or volume handling, so the waking press is swallowed and
    // never doubles as a command.
    else if(!(sleepOn() && sleepIsBleStandby()))
    {
      if(currentCmd == CMD_NETPLAY && netSwallowRelease)
        netSwallowRelease = false;   // release used up by the "设置" hold
      else if(currentCmd == CMD_NETPLAY && netReleaseBack)
      {
        // Released after the "←返回" prompt came up and before the "设置"
        // mark: one navigation step back. 搜索页例外 —— 它有自己的短按
        // 动作（左侧进右侧 / 右侧回「选」），不退出搜索页。
        netReleaseBack = false;
        if(!netPlaySearchShortStep())
          clickNetPlayBack();
        needRedraw = true;
      }
      else if(currentCmd == CMD_NETPLAY && button.wasClicked)
      {
        // A quick click is the confirm gesture (open a row, play or pause).
        // It fires at once; 返回 is the 0.4 s hold-release gesture.
        needRedraw |= handleClick(false);
      }
      else if(currentCmd == CMD_MEMORY && memSwallowClick)
        memSwallowClick = false;   // release used up by the 0.3 s 存储电台 hold
      else
        needRedraw |= handleClick(button.wasShortPressed);
    }
  }



  // 电波收音机 and 网络播放 are mutually exclusive. Entering the 网络播放
  // desktop powers the 收音机芯片 down: its analog path would only add hiss to
  // the I2S playback and the chip draws current for nothing. The onboard
  // analog amplifier is switched off with it -- a powered-down chip leaves
  // its analog output floating, which the amp would reproduce as hum
  // (same sequence as Bluetooth standby). Leaving the desktop (any command
  // that closes it) stops network playback and wakes the
  // receiver again like TV style standby: tuning, bandwidth and DSP patch
  // state are all restored, and the volume fades back in.
  {
    static bool netplayRadioOff = false;
    if(currentCmd == CMD_NETPLAY && !netplayRadioOff)
    {
      netplayRadioOff = true;
      // Soft entry: fade the volume out, drop the onboard amplifier, then
      // power the chip down (radioStandbyEnter no-ops if already down).
      muteOn(MUTE_TEMP, true, true);
    }
    else if(currentCmd != CMD_NETPLAY && netplayRadioOff)
    {
      netplayRadioOff = false;
      netRadioStop();
      // 网络播放 borrowed Wi-Fi; give the radio its own Wi-Fi setting back
      // (关 stays 关) so the two sides remain independent.
      netPlayRestoreRadioWifi();
      // The radio's power timers were paused while 网络播放 was up: restart them
      // from now instead of firing the moment the radio screen returns.
      elapsedSleep = millis();
      offTimerRestart();
      standbyTimerRestart();
      if(false)
      {
        // Unmute with MUTE_TEMP so a mute the user set beforehand survives,
        // then make sure the onboard amplifier is back: the MUTE_TEMP unmute
        // skips the amp while the user mute is still held.
        muteOn(MUTE_TEMP, false, true);
        if(PIN_AMP_EN >= 0 && !sleepOn()) digitalWrite(PIN_AMP_EN, HIGH);
      }
      needRedraw = true;
    }
  }

  // Each source executes independently, so simultaneous inputs are not lost.
  needRedraw |= serialLoop(usbModeIdx);
  needRedraw |= bleLoop(bleModeIdx);
  needRedraw |= tcpLoop(tcpModeIdx);
  uint32_t currentTime = millis();
  const bool heldRotation = physicalPushAndRotate || blePushAndRotate();
  needRedraw |= heldRotation != pushAndRotate;
  pushAndRotate = heldRotation;
  if(pushAndRotate) touchActivity();

  // Disable commands control
  if((currentTime - elapsedCommand) > ELAPSED_COMMAND)
  {
    if(currentCmd != CMD_NONE && currentCmd != CMD_SEEK && currentCmd != CMD_SCAN && currentCmd != CMD_MEMORY && currentCmd != CMD_FREQENTRY && currentCmd != CMD_NETPLAY)
    {
      currentCmd = CMD_NONE;
      needRedraw = true;
    }

    elapsedCommand = currentTime;
  }

  // Display sleep timeout. The radio's 睡眠定时 is part of the radio config, so
  // it is paused while 网络播放 is up (the network side has its own timers); the
  // idle interval restarts from the moment the radio screen comes back.
  //
  // 临时热点 / 临时连接期间也不会熄屏：轻睡和 CPU 休眠都会 netStop()，屏幕
  // 一黑热点或连接就断了。等看门狗结束会话、恢复原 Wi-Fi 设置后，计时重新开始。
  if(currentCmd == CMD_NETPLAY || netTempActive())
    elapsedSleep = currentTime;
  else if(currentSleep && !sleepOn() &&
          ((currentTime - elapsedSleep) > currentSleep * 1000))
  {
    sleepOn(true);
    // CPU sleep can take long time, renew the timestamps
    elapsedSleep = elapsedCommand = currentTime = millis();
  }

  if((currentTime - elapsedRSSI) > MIN_ELAPSED_RSSI_TIME)
  {
    elapsedRSSI = currentTime;
  }

  // Periodically check received RDS information
  if((currentTime - lastRDSCheck) > RDS_CHECK_TIME)
  {
    lastRDSCheck = currentTime;
  }


  // Tick preferences time, saving changes when there has
  // been no activity for a while
  prefsTickTime();

  // Apply queued web operations, then advance WiFi and time synchronization.
  { uint32_t t = millis(); needRedraw |= webTick(); probeSlow("网页", t); }
  netShareDbgMark(102);
  needRedraw |= netTickTime();

  // 配网页只跟临时热点会话走：会话结束（看门狗恢复原 Wi-Fi 设置）就收页。
  if(apInfoShowing() && !netTempActive())
  {
    apInfoHide();
    needRedraw = true;
  }
  // 载入 EiBi 等临时连接联网成功后再开始下载。

  // Update clock display
  needRedraw |= clockUpdate();

  // Periodically refresh the main screen
  // This covers the case where there is nothing else triggering a refresh
  if(needRedraw) background_timer = currentTime;
  if((currentTime - background_timer) > BACKGROUND_REFRESH_TIME)
  {
    if(currentCmd == CMD_NONE) needRedraw = true;
    background_timer = currentTime;
  }

  // Expire status messages even when no other display content changes.
  needRedraw |= statusTick(millis());


  // Redraw screen if necessary
  // 起播预热（R73 方案 C → R188 收紧）：刚进入播放的几秒，解码任务要先把输出
  // 缓冲填满，这段时间做全屏重画会把开曲拖成断续。b194 实测起播头几秒
  // `慢 重画 287~437ms`（R141 同源、比原来 200ms 更重），旧参数 2500ms 窗口内
  // 每 600ms 一帧 ≈ 4 帧 × 400ms = 1.6s CPU 被重画占用。R188 收紧为：
  // 窗口 3200ms、间隔 1200ms（约 2~3 帧），并把"预热中"标志交给绘制层，
  // 让播放页跳过频谱柱与滚动标题等纯动画（只画进度/时间/状态）。
  // 输入事件照常生效，只是画面最多晚 1.2 秒；窗口结束自动恢复全动画。
  // R188F 治本：起播冻结整屏（b195/b197 实测方案1+2无效——慢重画不降反升，
  // 栈恒为 drawScreen 一条链 200~543ms，抢 HE-AAC 解码核 = "卡卡卡"）。
  // 与旧方案区别：不再"限间隔/跳动画"（治标且无效），而是起播期干脆不画整屏，
  // 只每 500ms 局部刷进度条+时间码（netPlayProgressFastTick 直画 tft），让解码
  // 任务独占 CPU。解冻信号用「首声事件」而非固定秒数：netRadioHadAudio() 一真
  // 就解冻；非渐进 M4A 等久不出声的用 6 s 兜底，避免进度条一直不动。
  // 只对"文件/播客起播"（owner != NONE）冻结；电台起播 owner=NONE 不冻，
  // 且 currentCmd==CMD_NETPLAY 才冻，收音机页完全不受影响。
  static int8_t warmState = -1;
  static uint32_t warmAt = 0;
  static uint32_t warmProgressAt = 0;
  static bool warmThawed = false;
  static bool wasFrozen = false;
  // R188F: 点播后必须先完整画出播放页一帧再冻结，否则 netPlayProgressFastTick()
  // 会按播放页坐标直接往物理屏画进度/时间，叠在还没换掉的列表页上 -> 花屏。
  static bool wasPlayerUi = false;
  static bool playerPageDrawn = false;
  bool freezeScreen = false;
  {
    const int8_t rs = netRadioState();
    if(rs != warmState)
    {
      warmState = rs;
      if(rs == NETRADIO_CONNECTING || rs == NETRADIO_PLAYING)
      {
        // 新一次起播（CONNECTING 进入）才重置；PLAYING 是首声后状态，不重置
        if(rs == NETRADIO_CONNECTING)
        {
          warmAt = millis();
          warmThawed = false;
        }
      }
      else if(rs == NETRADIO_IDLE)
        warmThawed = false;
    }
    const bool filePlay = netRadioFileOwner() != NETRADIO_OWNER_NONE;
    const uint32_t since = (uint32_t)(millis() - warmAt);
    const bool playerUi = netPlayerUiActive();
    if(playerUi && !wasPlayerUi) playerPageDrawn = false;  // 刚跳进播放页：先画一帧
    wasPlayerUi = playerUi;
    if(!warmThawed && filePlay && playerUi && playerPageDrawn &&
       currentCmd == CMD_NETPLAY &&
       (rs == NETRADIO_CONNECTING || rs == NETRADIO_PLAYING))
    {
      // 首声到达 或 6 s 兜底 → 解冻
      if(netRadioHadAudio() || since >= 6000)
        warmThawed = true;
      else
        freezeScreen = true;
    }
    netPlayWarmupSet(freezeScreen);   // 绘制层：冻结期跳过频谱/滚动标题
    // 解冻那一帧强制全量重画，把冻结期间没画的标题/状态条/频谱一次补齐。
    if(wasFrozen && !freezeScreen) needRedraw = true;
    wasFrozen = freezeScreen;
  }

  if(freezeScreen)
  {
    // 冻结期丢弃一切自动整屏重画，只局部刷进度/时间（500ms 一次）。
    // 用户主动按键触发的 drawScreen 走下面 needRedraw 之外的独立路径，照常响应。
    needRedraw = false;
    if((uint32_t)(millis() - warmProgressAt) >= 500)
    {
      warmProgressAt = millis();
      netPlayProgressFastTick();
    }
  }
  if(needRedraw)
  {
    uint32_t t = millis();
    netShareDbgMark(120);
    drawScreen();
    netShareDbgMark(121);
    probeSlow("重画", t);
    // R188F: 播放页已经完整画过一帧，下一轮起允许起播冻结。
    if(netPlayerUiActive()) playerPageDrawn = true;
  }

  // 电平条最后画：整屏推送之后再把这一小块盖上去，不会被旧的一帧覆盖，
  // 即使某次全屏重画很慢，条子也会在这一轮结束时立刻更新。
  if(currentCmd == CMD_NETPLAY) netLevelMeterFastTick();

  // 目录缓存补写：只在没播放、没在读目录、列表没换过时写一次 LittleFS。
  // 绝不能放在后台浏览任务里写（写 Flash 与重绘、Wi-Fi 中断撞车会 panic）。
  nsCacheIdleTick();

  // 记住当前界面（网络播放=1 / 收音机=0）；崩溃重启时按它回到原来那一页。
  {
    static uint8_t rtcMode = 0xFF;
    const uint8_t mode = (currentCmd == CMD_NETPLAY) ? 1 : 0;
    if(mode != rtcMode)
    {
      rtcMode = mode;
      rtcScreenNetplay = mode;
    }
  }

  // Add a small default delay in the main loop
  delay(5);
}
