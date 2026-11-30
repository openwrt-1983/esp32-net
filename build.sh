#!/usr/bin/env bash
#
# 修改前必读 —— esp32-net/实施规划.md（实时台账）规则清单 + 待确认清单。
# 硬规则（2026-11-30 14:20 起）：默认只编/只发 4M，无 PSRAM 的 Ka-Radio32
# 硬件；8M/16M 保留为历史变体但不作为默认交付。默认增量编译，clean 才全量。
#
# Build esp32-net for the target board:
#   out/4M/  - ESP32-WROOM-32, 4 MB flash, no PSRAM, single factory app
#              (partitions_4M.csv, app slot 3.8 MB; no OTA)
#   out/8M/  - legacy S3 build
#   out/16M/ - legacy S3 build
#
# 所有第三方依赖都内置在 esp32-net/libraries/ 下，clone 后无需另装库。
# 收音机芯片（SI4732/SI4735）相关源码已从本项目剔除，仅保留网络播放。
#
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
ARDUINO_CLI="${ARDUINO_CLI:-$HOME/bin/arduino-cli}"

SKETCH="$ROOT/esp32-net"
LIB_AUDIO="$SKETCH/libraries/ESP32AudioI2S"
LIB_SMB="$SKETCH/libraries/TinySMB"
# 第三方依赖也内置在仓库里（与 ~/Arduino/libraries 同版本的源码副本），
# 换机器 / 别人克隆下来不用先装库就能直接编译。
LIB_GFX="$SKETCH/libraries/LovyanGFX"
LIB_ASYNC="$SKETCH/libraries/AsyncTCP"
LIB_WEB="$SKETCH/libraries/ESPAsyncWebServer"
LIB_JSON="$SKETCH/libraries/ArduinoJson"

# 4M target is the classic ESP32 (Ka-Radio32 schematic: WROOM-32, no PSRAM).
# The legacy 8M/16M variants stay on ESP32-S3 with OPI PSRAM.
FQBN_4M="PSRAM=disabled,CPUFreq=240,FlashMode=dio,PartitionScheme=custom,DebugLevel=none"
FQBN_LEGACY="CDCOnBoot=cdc,PSRAM=opi,CPUFreq=240,USBMode=hwcdc,FlashMode=qio,PartitionScheme=custom,DebugLevel=none"
BOARD_4M="esp32:esp32:esp32"
BOARD_LEGACY="esp32:esp32:esp32s3"

# /tmp is often a small tmpfs; arduino-cli unpacks a lot while it builds.
export TMPDIR="${TMPDIR:-$HOME/build-tmp}"
mkdir -p "$TMPDIR"

# The core's prebuild hook copies <sketch>/partitions.csv into the build dir,
# so swap in the variant's table before each compile and restore the default
# (4M) file afterwards, keeping the working tree clean.
restore_partitions() { cp "$SKETCH/partitions_4M.csv" "$SKETCH/partitions.csv"; }
trap restore_partitions EXIT

build_variant()
{
  local size="$1"
  local outdir="$ROOT/out/$size"
  local staging="$ROOT/out_staging/$size"
  local fqbn board fqbn_opts
  if [ "$size" = "4M" ]; then
    board="$BOARD_4M"
    fqbn_opts="$FQBN_4M"
  else
    board="$BOARD_LEGACY"
    fqbn_opts="$FQBN_LEGACY"
  fi
  fqbn="$board:FlashSize=$size,$fqbn_opts"
  local csv="$SKETCH/partitions_${size}.csv"
  local bin app_size bin_size

  # 先编译到暂存目录：编译或体积检查失败时，out/ 里上一版固件原样保留，
  # 随时可以烧。只有新固件全部就绪，才替换 out/ 里的旧文件
  # （用户规则 2026-11-25：改代码不许把已编译的固件删掉）。
  rm -rf "$staging"
  mkdir -p "$staging"

  echo "=== variant ${size}: $fqbn ==="
  cp "$csv" "$SKETCH/partitions.csv"

  "$ARDUINO_CLI" compile \
    --fqbn "$fqbn" \
    --library "$LIB_AUDIO" \
    --library "$LIB_SMB" \
    --library "$LIB_GFX" \
    --library "$LIB_ASYNC" \
    --library "$LIB_WEB" \
    --library "$LIB_JSON" \
    --warnings all \
    --build-path "$ROOT/build_$size" \
    --output-dir "$staging" \
    "$SKETCH"

  #
  # arduino-cli reports size against the whole addressable space, not the
  # sketch partition table, so an image larger than the ota_0 slot slips
  # through and bricks the unit at the next flash. Enforce it here (a
  # partition change needs USB flashing anyway, see docs/source/flash.md).
  #
  bin="$staging/esp32-net.ino.bin"
  app_size=$(( $(grep -E '^app0,' "$csv" | cut -d, -f5 | tr -d ' ') ))
  bin_size=$(stat -c %s "$bin")
  if [ "$bin_size" -gt "$app_size" ]; then
    echo "ERROR: firmware is $bin_size bytes but the app0 partition is only $app_size bytes." >&2
    echo "       Shrink the firmware or grow app0/app1 in partitions_${size}.csv." >&2
    echo "       out/$size keeps the previous good build." >&2
    exit 1
  fi
  echo "firmware $bin_size / app partition $app_size bytes: OK"

  # Label the artifacts: suffix every file with the release tag b<N> so the
  # version is visible in the filename (b<N> = the build-tag above).
  cp "$bin"                         "$staging/esp32-net_${size}-b${TAG}.bin"
  cp "$staging/esp32-net.ino.merged.bin" "$staging/esp32-net_${size}.merged-b${TAG}.bin"
  cp "$staging/esp32-net.ino.bootloader.bin" "$staging/esp32-net_${size}.bootloader-b${TAG}.bin"
  cp "$staging/esp32-net.ino.partitions.bin" "$staging/esp32-net_${size}.partitions-b${TAG}.bin"
  cp "$ROOT/build_${size}/boot_app0.bin"   "$staging/esp32-net_${size}.boot_app0-b${TAG}.bin"

  # Drop the raw arduino-cli output (duplicate names, .elf, .map): keep exactly
  # the five files that are flashed, so there is never a "which one is new?".
  find "$staging" -maxdepth 1 -type f \
    ! -name "esp32-net_${size}-b${TAG}.bin" \
    ! -name "esp32-net_${size}.merged-b${TAG}.bin" \
    ! -name "esp32-net_${size}.bootloader-b${TAG}.bin" \
    ! -name "esp32-net_${size}.partitions-b${TAG}.bin" \
    ! -name "esp32-net_${size}.boot_app0-b${TAG}.bin" -delete

  # 新固件齐了，才动 out/：删旧文件、把暂存目录搬过去。
  # 全新克隆里没有 out/，先建出来，否则 mv 会因父目录不存在而失败。
  mkdir -p "$ROOT/out"
  rm -rf "$outdir"
  mv "$staging" "$outdir"
}

# fw= 里的 __TIME__ 只有在 esp32-net.ino 被重新编译时才会刷新，而 arduino-cli
# 是按文件内容做缓存的：只碰 mtime（touch）不会触发重编。所以每次编译前把
# 「// build-tag b<N>」这行的编号自增一次，文件内容变了必然重编，fw= 才是这次
# 真实的编译时间。这个编号只是缓存钥匙，不出现在固件版本号里（版本号统一是
# esp32-net，后续发布用 -1 / -2 / -3 后缀区分）。
TAG=$(grep -oE 'build-tag b[0-9]+' "$SKETCH/esp32-net.ino" | head -1 | grep -oE '[0-9]+$')
if [ -n "$TAG" ]; then
  sed -i "s/build-tag b${TAG}/build-tag b$((TAG + 1))/" "$SKETCH/esp32-net.ino"
fi

# 编译缓存：arduino-cli 按文件内容哈希复用 .o。
# 默认保留缓存走增量编译——只重编内容变化的文件，平时改一两个文件几十秒搞定。
# build-tag 每次自增已改变 esp32-net.ino 内容，ino 必然重编，所以 fw= 的 __TIME__ 照常刷新，
# 其余未改文件复用缓存。需要全量重编时显式传 clean：./build.sh 16M clean
if [ "${2:-}" = "clean" ]; then
  echo "clean: 清掉编译缓存，全量重编"
  rm -rf "$ROOT/build_8M" "$ROOT/build_16M"
fi

# 2026-11-30 用户指定目标板为 4M 无 PSRAM：./build.sh 无参 == ./build.sh 4M。
# 历史变体仍可显式传 8M / 16M；all 保留为 8M + 16M 的历史含义。
# 第二个参数 clean = 全量清缓存重编（不传则增量，默认保留 build_* 缓存）。
VARIANTS="${1:-4M}"
if [ "$VARIANTS" = "all" ]; then
  build_variant 8M
  build_variant 16M
  sizes="8M 16M"
else
  build_variant "$VARIANTS"
  sizes="$VARIANTS"
fi
echo
echo "Artifacts in $ROOT/out:"
for size in $sizes; do
  echo "--- $size ---"
  md5sum "$ROOT/out/$size"/esp32-net_"$size"*.bin
done
