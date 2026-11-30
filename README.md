# esp32-net

一个运行在 **ESP32（经典 ESP32-WROOM-32，4 MB Flash，无 PSRAM）** 上的**网络音乐 / 网络电台播放器**固件，中文界面，通过 I2S 外接 MAX98357 DAC 出声，用单个旋转编码器操作，配 0.96 寸 SPI 彩色屏。

- 当前固件版本：**`esp32-net`**（这是全新重置后的第 1 个版本）
- 目标硬件：Ka-Radio32 类板（详见下方「硬件」一节）
- 分支性质：**从上游收音机固件剥离收音机部分后、只保留并强化网络播放的独立分支**

> **关于本仓库的来历与署名**
>
> 本项目最初来源于开源项目 [esp32-si4732/esp32-net](https://github.com/esp32-si4732/esp32-net)（及作者后续改名/迁移的仓库）的分支，原始代码是「ESP32-S3 + SI4732 收音机芯片」的 FM/AM/SW/SSB 接收机固件，并带有一套中文界面。本仓库在该基础上做了大规模改造。
>
> **本分支后续的全部工作——需求分析、方案设计、源码改名、收音机代码剔除、网络播放功能整理、4 MB/无 PSRAM 适配、蓝牙保留、编译脚本编写、固件编译打包、故障排查修复、本文档撰写以及 Release 发布，全部由 AI 自动完成。** 具体是哪一款 AI 不重要，这里不指明，也不主张任何 AI 署名或品牌。设备持有者只负责提出需求、真机烧录、实测与验收。上游作者的原始代码仍按其原许可发布；本仓库新增 / 修改部分在遵循上游许可的前提下贡献。
>
> 修改与排错的完整台账见 [`esp32-net/实施规划.md`](esp32-net/实施规划.md)。

---

## 这是干什么的

插上 Wi-Fi，它就是一台网络串流播放器：

- **网络电台**：在线电台目录 / 搜索 / 收藏，支持 icy 流
- **蜻蜓 FM**：按目录点播
- **播客**：RSS 订阅、分集列表、断点续播、最近播放
- **局域网串流 / 网盘**：Samba、WebDAV、Subsonic 直接播放
- **蓝牙**：标准蓝牙功能保留可用
- **本地播放与网页管理**：浏览器打开设备 IP 即可管理电台、播客源、网盘账号、WiFi、系统设置

声音走 **I2S → MAX98357**，不经过任何收音机芯片。操作靠**一个旋转编码器**（旋转选菜单 / 切歌，短按确认，长按弹出设置面板）。

---

## 硬件

目标板是 **Ka-Radio32 类板**，参考硬件项目 <https://github.com/karawin/Ka-Radio32>（含电路图 `images/schemekaradio32.jpg`）。

### 主控

| 项目 | 参数 |
|---|---|
| 芯片 | ESP32-WROOM-32（经典 ESP32，双核 Xtensa LX6） |
| Flash | 4 MB，**无 PSRAM** |
| 分区 | 单 factory app（`app0 @0x10000, 0x3D0000`），无 OTA，升级靠 USB 整片烧录 |
| 编译目标 | `esp32:esp32:esp32`，`FlashSize=4M, PSRAM=disabled, FlashMode=dio, CPUFreq=240` |
| 工具链 | Arduino CLI + ESP32 Arduino Core 3.3.12 |

### 引脚对应（已编译进固件默认值）

| 外设 | ESP32 GPIO |
|---|---:|
| 旋转编码器 ENC_A / ENC_B / ENC_BTN | **16 / 17 / 5** |
| ST7735S 0.96" SPI 屏 SCK / MOSI / DC(A0) / CS / RST | **18 / 23 / 14 / 13 / 2** |
| 屏幕背光 LCD_LED | 硬件固定接 3V3，固件用空脚 IO27 作哑 PWM |
| MAX98357 I2S LRCK(WS) / BCLK / DIN | **25 / 26 / 22** |
| I2C SCL / SDA（当前未接从机） | 14 / 13 |
| IR / 状态 LED | 21 / 4 |

> 屏幕是 0.96 寸 **80×160** 竖屏（ST7735S）。固件内部仍用 320×170 虚拟画布，通过 `ScaledSprite` 自动缩放到物理分辨率，因此上层 UI 坐标无需逐处改写。
>
> 音频解码：AAC / HE-AAC / MP3 / WAV / FLAC / Ogg Vorbis / Opus / CELT / Silk 均已内置。

---

## 源码来历与改造过程

1. **上游**：`esp32-si4732/esp32-net`，v2.45 时代的「ESP32-S3 + SI4732」收音机固件，带中文界面；上游本身不含网络播放。
2. **网络播放分支**：在其基础上新增了整套网络播放能力（网络电台 / 蜻蜓 FM / 播客 RSS / Samba / WebDAV / Subsonic / 最近播放 / 拼音搜台 / I2S 音频输出），与收音机并存，主菜单切换。
3. **改名**：源码中 `ats-mini-cn-net`、`ats-mini`、`ATS-Mini` 等字样统一改为 `esp32-net`，目录名、文件名、AP 热点名一并统一（约 1006 处、59 个文件）。AP 名链路：`Common.h` 的 `RECEIVER_NAME "esp32-net"` → `Network.cpp` 的 `apSSID` → `WiFi.softAP()`。
4. **剔除收音机**：删除全部 SI4732/SI4735 收音机源码（扫描、存台、EiBi、patch、频段、布局、菜单项、Web 路由、备份字段等），删除 `libraries/SI4732` 库；保留网络播放及其电源/静音相关脚位。
5. **换板适配**：从 ESP32-S3 + 8M/16M + OPI PSRAM 迁移到经典 ESP32 + 4M + 无 PSRAM，重做分区表、引脚、缓冲上限、分配器与启动保护（详见下节）。
6. **修复**：修复了无 PSRAM 板上「检测到无 PSRAM 就 `while(1)` 死循环」导致的屏不亮 / 无 AP 问题，以及多轮编译错误与运行时问题。

### 4 MB / 无 PSRAM 的关键适配

- `build_opt.h` 只保留 `-DKARADIO32_4M_NOPSRAM` 与 `-DCONFIG_ASYNC_TCP_STACK_SIZE=8192`。**不再用 `-Dps_malloc=...` 全局宏**——那会把 ESP32 core 自身的 `ps_malloc()` 定义改名成 `malloc()` 造成重复符号，还会把 libfaad 的成员函数 `NeaacDecoder::ps_free()` 改坏。改为新增 `NoPsRamAlloc.h`，由需要的 sketch 源文件和自带库文件显式 include，只把这些调用点映射到普通堆。
- 音频主缓冲 2 MB → 48 KB，reserve 64 KB → 8 KB；WebDAV / RSS / Subsonic 正文上限 512 KB → 32 KB；电台 / 播客 / 蜻蜓 / 收藏 / 目录条目上限按 4M 内存取 1/3~1/10。
- `spr.setPsram(false)`；新增 `ScaledSprite` 做虚拟画布到物理屏的缩放。
- **蓝牙完整保留**。为在不砍蓝牙的前提下过 IRAM，新增 `DateTimeCompat.cpp`，提供轻量 `strftime()/strptime()`（覆盖 `%Y %m %d %H %M %S %a %b` 等项目与 HTTP 日期格式），省下约 5 KB IRAM。
- DRAM 接近上限时，下调 Subsonic 静态歌单数组（128 → 120）而非删功能。
- 分区 CSV 去 BOM、去重叠的 `phy_init`。
- 启动保护：用 `#if !defined(KARADIO32_4M_NOPSRAM)` 跳过「无 PSRAM 停机」段，4M 构建直接跳过。

> 经验教训：编译成功 ≠ 能启动。移植到无 PSRAM 板时必须全局搜 `getPsramSize()` / `while(1)`，并用真机验证。

---

## 固件下载与烧录

每个 Release 提供一个固定名称的压缩包：**`esp32-net_firmware.zip`**（名称不随版本变化）。包内是 5 个已按烧录地址命名的 bin：

| 文件 | 烧录地址 |
|---|---|
| `esp32-net_bootloader_0x1000.bin` | `0x1000` |
| `esp32-net_partitions_0x8000.bin` | `0x8000` |
| `esp32-net_boot_app0_0xe000.bin` | `0xe000` |
| `esp32-net_app_0x10000.bin` | `0x10000` |
| `esp32-net_merged_0x0.bin` | `0x0`（整片，推荐） |

最简单的方式是只烧整片镜像：

```bash
esptool.py --chip esp32 --port /dev/ttyUSB0 erase_flash
esptool.py --chip esp32 --port /dev/ttyUSB0 write_flash 0x0 esp32-net_merged_0x0.bin
```

也可以按地址分别烧 5 个 bin（适合只更新某一分区）：

```bash
esptool.py --chip esp32 --port /dev/ttyUSB0 write_flash \
  0x1000 esp32-net_bootloader_0x1000.bin \
  0x8000 esp32-net_partitions_0x8000.bin \
  0xe000 esp32-net_boot_app0_0xe000.bin \
  0x10000 esp32-net_app_0x10000.bin
```

> ⚠️ 刷机有风险：动手前确认有 USB 串口线、会 `esptool.py`、能随时救砖。整片镜像会清空设置。4M 分区无 OTA，升级必须 USB 整片烧录。

### 第一次开机配网

开机后设备发出 Wi-Fi 热点 **esp32-net**。用手机连上，浏览器打开 `192.168.4.1` 填家里 WiFi 的 SSID / 密码。之后在路由器后台或设备网页 `/` 查看设备 IP，用 `http://<设备 IP>/` 进入网页管理。

网页管理常用路径：`/` 首页状态、`/wifi` WiFi 设置、`/netradio` 电台 / 播客源 / 网盘账号、`/log` 日志、`/screenshot.bmp` 截图。

---

## 自己编译

仓库已内置全部依赖库（`esp32-net/libraries/` 下 6 个），clone 后无需另装库即可编译。需要本机有 Arduino CLI（默认在 `$HOME/bin/arduino-cli`，可用 `ARDUINO_CLI` 环境变量覆盖）与 ESP32 Arduino Core 3.3.12。

```bash
./build.sh          # 等价于 ./build.sh 4M，编译 4M 目标
./build.sh 4M clean # 全量清缓存重编
```

产物在 `out/4M/`，每次 5 个文件（app / bootloader / partitions / boot_app0 / merged）。脚本会把生成的 app 与 `app0` 分区容量比对，放不下就直接报错，避免编出会变砖的镜像。

> 系统 `/tmp` 若很小，先设 `TMPDIR` 指向一个大分区，例如 `TMPDIR=/mnt/sdb1/tmp-build ./build.sh`。

---

## 版本规则

- 固件版本名**永远是 `esp32-net`**，文件名一个字符都不变。
- 迭代号只出现在 Git 标签 / Release 标题里：本次首发是 `esp32-net`，后续依次为 `esp32-net-1`、`esp32-net-2`、`esp32-net-3` ……
- 每次发布都替换同名 Release 附件里的 `esp32-net_firmware.zip`。

---

## 目录结构

```
.
├── README.md                 本说明
├── LICENSE                   许可证
├── build.sh                  编译脚本
└── esp32-net/
    ├── esp32-net.ino         主程序
    ├── 实施规划.md            完整改动 / 排错台账
    ├── partitions_4M.csv      4M 分区表（默认）
    ├── build_opt.h            4M 无 PSRAM 编译宏
    ├── *.cpp / *.h            网络播放 / 解码 / 蓝牙 / 网页 / 显示 / 编码器等
    └── libraries/             内置依赖库
        ├── ArduinoJson
        ├── AsyncTCP
        ├── ESP32AudioI2S
        ├── ESPAsyncWebServer
        ├── LovyanGFX
        └── TinySMB
```
