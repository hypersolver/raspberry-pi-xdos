#!/usr/bin/env bash
set -euo pipefail
base=$1
out=$2
# Build identity: kernel IMG name and paired XAPP prefix (defaults keep FVMNET2 / N9).
tag=${XDOS_BUILD_TAG:-FVMNET2}
prefix=${XDOS_APP_PREFIX:-N9}
src=$(cd "$(dirname "$0")" && pwd)
work=$(mktemp -d "${base%/*}/filesv2.XXXXXX")
mkdir -p "$out"
echo "$work" > "$out/workdir.txt"
cp -a "$base/circle" "$work/circle"
circle=$work/circle
sample=$circle/sample/xdos-sdboot
cp "$src"/kernel/* "$sample/"
# 0045: delay() in a full-screen sketch's loop() keeps LVGL and the pointer running
# (kernel.cpp xdos_sketch_delay); elsewhere delay() is unchanged.
"${PACK_PYTHON:-python3}" - "$sample/xdos_arduino/arduino_core.cpp" <<'PYDELAY'
import sys
p=sys.argv[1]; s=open(p).read()
a='extern "C" void delay(unsigned long ms) {\n'
if s.count(a)!=1: sys.exit("arduino_core.cpp: delay() not found")
s=s.replace(a,'extern "C" int xdos_sketch_delay(unsigned long ms);\n'+a+'    if (xdos_sketch_delay(ms)) return;\n')
open(p,'w').write(s)
PYDELAY
printf 'DEFINE += -DXDOS_BUILD_TAG=\\"%s\\" -DXDOS_APP_PREFIX=\\"%s\\"\n' "$tag" "$prefix" >> "$circle/Config.mk"
if [ "${XDOS_HANGMON:-0}" != 0 ]; then echo "DEFINE += -DXDOS_HANGMON=${XDOS_HANGMON}" >> "$circle/Config.mk"; fi   # 0141 hang monitor (test builds)
# 0145 boot speed: skip Circle's ~1 s delay-loop calibration (only prints "SpeedFactor";
# sysconfig.h: "you can reduce the time needed for booting, if you disable this").
if [ "${XDOS_CALIBRATE_DELAY:-0}" != 1 ]; then echo 'DEFINE += -DNO_CALIBRATE_DELAY' >> "$circle/Config.mk"; touch "$circle/lib/timer.cpp"; fi
tool="$src/xappv2-tools"   # packer + export-table generator (R17), versioned with the kernel
flags=(-Os -mcpu=cortex-a53 -marm -mfloat-abi=hard -mfpu=neon-vfpv4 -ffreestanding -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -fno-exceptions -fno-rtti -mword-relocations -DRASPPI=3 -DAARCH=32 -DLV_CONF_INCLUDE_SIMPLE -I "$circle/addon/lvgl/lvgl" -I "$circle/addon/lvgl" -I "$circle/include" -I "$sample" -Wall -Wextra)
for app in files notepad calculator paint terminal; do
    arm-none-eabi-g++ "${flags[@]}" -c "$src/apps/$app.cpp" -o "$work/$app.o"
done
arm-none-eabi-g++ "${flags[@]}" -c "$src/apps/media.cpp" -o "$work/video.o"
arm-none-eabi-g++ "${flags[@]}" -DXDOS_MUSIC_APP -c "$src/apps/media.cpp" -o "$work/music.o"
arm-none-eabi-g++ "${flags[@]}" -I "$circle/addon" -c "$sample/webtask.cpp" -o "$work/webtask.o"
arm-none-eabi-g++ "${flags[@]}" -c "$src/apps/browser.cpp" -o "$work/browser-ui.o"
# 0125 HTTPS: mbedTLS 3.6.4 (Apache-2.0; 3.6.3+ reassembles fragmented handshake messages) linked into the Browser XAPP (the kernel has no
# room below the XAPP RAM at 3 MiB). XDOS config: mbedtls-xdos/xdos_mbedtls_config.h.
# Source: MBEDTLS_DIR, or a shallow clone of v3.6.4. / mbedTLS 連進 Browser XAPP。
mbedtls="${MBEDTLS_DIR:-$HOME/r16/ext/mbedtls364}"
if [ ! -f "$mbedtls/library/ssl_tls.c" ]; then
    git clone --depth 1 -b v3.6.4 https://github.com/Mbed-TLS/mbedtls.git "$mbedtls"
fi
tlsflags=(-Os -mcpu=cortex-a53 -marm -mfloat-abi=hard -mfpu=neon-vfpv4 -ffreestanding -fno-builtin
          -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables
          -mword-relocations -I "$mbedtls/include" -I "$mbedtls/library" -I "$src/mbedtls-xdos"
          '-DMBEDTLS_CONFIG_FILE="xdos_mbedtls_config.h"')
mkdir -p "$work/mbedtls"
for c in "$mbedtls"/library/*.c; do
    arm-none-eabi-gcc "${tlsflags[@]}" -c "$c" -o "$work/mbedtls/$(basename "$c" .c).o"
done
rm -f "$work/libmbedxdos.a"
arm-none-eabi-ar rcs "$work/libmbedxdos.a" "$work"/mbedtls/*.o
# 0129 TLS core service: the kernel exports xdos_tls_* (kernel/xdos_tls_service.cpp) and
# loads the shared TLS module <prefix>TLS.XAPP on demand; mbedTLS left the Browser.
# TLS 核心服務：mbedTLS 移到共用模組 TLS.XAPP，Browser 只呼叫核心 API。
arm-none-eabi-g++ "${flags[@]}" -I "$circle/addon" -I "$mbedtls/include" -I "$src/mbedtls-xdos" \
    '-DMBEDTLS_CONFIG_FILE="xdos_mbedtls_config.h"' -Dxdos_tls_open=xdos_tlsm_open -Dxdos_tls_send=xdos_tlsm_send \
    -Dxdos_tls_recv=xdos_tlsm_recv -Dxdos_tls_info=xdos_tlsm_info -Dxdos_tls_close=xdos_tlsm_close \
    -c "$sample/xdos_tls.cpp" -o "$work/xdos_tls.o"
arm-none-eabi-g++ "${flags[@]}" -c "$src/apps/tlsd.cpp" -o "$work/tlsd-entry.o"
arm-none-eabi-ld -r -o "$work/tlsd.o" "$work/tlsd-entry.o" "$work/xdos_tls.o" "$work/libmbedxdos.a"
arm-none-eabi-ld -r -o "$work/browser.o" "$work/browser-ui.o" "$work/webtask.o"
# 0169 Doom (user 2026-11-28): doomgeneric e257a09 (GPL-2.0-only, so Z7DOOM.XAPP is GPL-2.0)
# with the XDOS platform layer apps/doom. Source: DOOMGENERIC_DIR, or a clone pinned to e257a09.
# Doom 移植：doomgeneric（GPL-2.0）＋ apps/doom 平台層；資料檔 freedoom1.wad 放 SD:/XDOS/DOOM/。
doomgeneric="${DOOMGENERIC_DIR:-$HOME/r16/ext/doomgeneric-e257a09}"
if [ ! -f "$doomgeneric/doomgeneric/doomgeneric.c" ]; then
    git clone https://github.com/ozkl/doomgeneric.git "$doomgeneric"
    git -C "$doomgeneric" checkout -q e257a09
fi
doomflags=(-O2 -mcpu=cortex-a53 -marm -mfloat-abi=hard -mfpu=neon-vfpv4 -ffreestanding -fno-builtin
           -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables
           -mword-relocations -w -DNORMALUNIX -DLINUX -DCMAP256 -DDOOMGENERIC_RESX=320 -DDOOMGENERIC_RESY=200
           -DFEATURE_SOUND -I "$src/apps/doom/include"
           -Dmalloc=doom_malloc -Dfree=doom_free -Dcalloc=doom_calloc -Drealloc=doom_realloc
           -Dvsnprintf=doom_vsnprintf -Dsnprintf=doom_snprintf)
mkdir -p "$work/doom"
for c in "$doomgeneric"/doomgeneric/*.c; do
    case "$(basename "$c")" in doomgeneric_*|*sdl*|*allegro*) continue ;; esac
    arm-none-eabi-gcc "${doomflags[@]}" -c "$c" -o "$work/doom/$(basename "$c" .c).o"
done
arm-none-eabi-gcc -Os -mcpu=cortex-a53 -marm -mfloat-abi=hard -mfpu=neon-vfpv4 -ffreestanding -ffunction-sections \
    -fdata-sections -mword-relocations -Wall -I "$circle/addon" -c "$src/apps/doom/doom_libc.c" -o "$work/doom/doom_libc.o"
arm-none-eabi-gcc "${doomflags[@]}" -I "$doomgeneric/doomgeneric" -c "$src/apps/doom/xdos_doom_sound.c" -o "$work/doom/xdos_doom_sound.o"   # 0171
# 0175 Doom music: Chocolate Doom 3.1.0's OPL music player and MIDI reader (GPL-2.0+) and
# Nuked OPL3 (LGPL-2.1+), driven by apps/doom/opl/opl_xdos.c. Source: CHOCODOOM_DIR, or a clone.
# 背景音樂：Chocolate Doom 的 OPL 音樂播放器＋Nuked OPL3 軟體合成。
chocodoom="${CHOCODOOM_DIR:-$HOME/r16/ext/chocolate-doom-3.1.0}"
if [ ! -f "$chocodoom/src/i_oplmusic.c" ]; then
    git clone --depth 1 -b chocolate-doom-3.1.0 https://github.com/chocolate-doom/chocolate-doom.git "$chocodoom"
fi
# 0180: DOSBox DBOPL (GPL-2.0+) from Chocolate Doom 2.2.1 replaces Nuked OPL3 for Doom music.
dbopldir="${DBOPL_DIR:-$HOME/r16/ext/chocolate-doom-2.2.1}"
if [ ! -f "$dbopldir/opl/dbopl.c" ]; then
    git clone --depth 1 -b chocolate-doom-2.2.1 https://github.com/chocolate-doom/chocolate-doom.git "$dbopldir"
fi
mkdir -p "$work/doom-opl"
cp "$dbopldir"/opl/dbopl.c "$dbopldir"/opl/dbopl.h "$work/doom-opl/"
cp "$chocodoom"/src/i_oplmusic.c "$chocodoom"/src/midifile.c "$chocodoom"/src/midifile.h \
   "$chocodoom"/opl/opl.h "$chocodoom"/opl/opl3.c "$chocodoom"/opl/opl3.h "$chocodoom"/opl/opl_queue.c "$chocodoom"/opl/opl_queue.h "$work/doom-opl/"
sed -i 's/^const music_module_t music_opl_module =/music_module_t music_opl_module =/' "$work/doom-opl/i_oplmusic.c"
# 0179 (Nuked idle-operator skip) stays available: build with XDOS_DOOM_OPL=nuked.
if [ "${XDOS_DOOM_OPL:-dbopl}" = nuked ]; then
    python3 "$src/apps/doom/opl/patch_opl3_idle.py" "$work/doom-opl/opl3.c"
    oplchip="$work/doom-opl/opl3.c"; opldef=
else
    oplchip="$work/doom-opl/dbopl.c"; opldef=-DXDOS_OPL_DBOPL
fi
for c in "$work/doom-opl"/i_oplmusic.c "$work/doom-opl"/midifile.c "$oplchip" "$work/doom-opl"/opl_queue.c "$src/apps/doom/opl/opl_xdos.c"; do
    # DBOPL builds its tables with pow/sin/log10; opl_xdos.c supplies them (no libm in the kernel ABI).
    case "$(basename "$c")" in dbopl.c) optflag="$opldef -Dpow=dbopl_pow -Dsin=dbopl_sin -Dlog10=dbopl_log10" ;; opl_xdos.c) optflag="$opldef" ;; *) optflag= ;; esac
    arm-none-eabi-gcc "${doomflags[@]}" $optflag -include "$src/apps/doom/include/xdos_doom_compat.h" -I "$work/doom-opl" \
        -I "$doomgeneric/doomgeneric" -c "$c" -o "$work/doom/opl_$(basename "$c" .c).o"
done
arm-none-eabi-g++ "${flags[@]}" -DCMAP256 -DDOOMGENERIC_RESX=320 -DDOOMGENERIC_RESY=200 -I "$circle/addon" \
    -I "$doomgeneric/doomgeneric" -c "$src/apps/doom/xdos_doom.cpp" -o "$work/doom/xdos_doom.o"
arm-none-eabi-g++ "${flags[@]}" -DXDOS_DOOM_FULL -DCMAP256 -DDOOMGENERIC_RESX=320 -DDOOMGENERIC_RESY=200 -I "$circle/addon" \
    -I "$doomgeneric/doomgeneric" -c "$src/apps/doom/xdos_doom.cpp" -o "$work/doom-full-platform.o"   # 0173 full-screen build
arm-none-eabi-ld -r -o "$work/doom.o" "$work"/doom/*.o
arm-none-eabi-ld -r -o "$work/doomfull.o" $(ls "$work"/doom/*.o | grep -v '/xdos_doom.o$') "$work/doom-full-platform.o"
# C15-7: SD-card images in LVGL (PNG / BMP / JPG decoders + image cache). Applied to
# the build copy before anything is compiled, so demos and the library agree.
sed -i -E -e 's/^(#define LV_USE_(LODEPNG|BMP|TJPGD)) +0/\1 1/' \
    -e 's/^(#define LV_CACHE_DEF_SIZE) +0/\1 (2 * 1024 * 1024)/' \
    -e 's/^(#define LV_IMAGE_HEADER_CACHE_DEF_CNT) +0/\1 32/' "$circle/addon/lvgl/lv_conf.h"
grep -E '^#define (LV_USE_(LODEPNG|BMP|TJPGD)|LV_CACHE_DEF_SIZE|LV_IMAGE_HEADER_CACHE_DEF_CNT) ' "$circle/addon/lvgl/lv_conf.h"
# FAT names are often upper case (C15T.BMP): make the BMP / JPG decoders accept the
# extension in any case (PNG is detected by its magic bytes already).
for f in "$circle/addon/lvgl/lvgl/src/libs/bmp/lv_bmp.c" "$circle/addon/lvgl/lvgl/src/libs/tjpgd/lv_tjpgd.c"; do
    grep -q '^#include <strings.h>' "$f" || sed -i '0,/^#include/s//#include <strings.h>\n#include/' "$f"
    sed -i -E 's/lv_strcmp\((lv_fs_get_ext\(fn\)|ext), "(bmp|jpg|jpeg)"\)/strcasecmp(\1, "\2")/g' "$f"
done
grep -n 'strcasecmp' "$circle/addon/lvgl/lvgl/src/libs/bmp/lv_bmp.c" "$circle/addon/lvgl/lvgl/src/libs/tjpgd/lv_tjpgd.c"
mkdir -p "$work/demo-conf"
sed -E 's/(#define (LV_USE_DEMO_WIDGETS|LV_USE_DEMO_BENCHMARK|LV_FONT_MONTSERRAT_26) +)0/\11/' "$circle/addon/lvgl/lv_conf.h" > "$work/demo-conf/lv_conf.h"
demo_flags=(-I "$work/demo-conf" -I "$sample/xdos_arduino" "${flags[@]}" -Wno-unused-parameter)
mapfile -t widget_sources < <(find "$circle/addon/lvgl/lvgl/demos/widgets" -name '*.c' | sort)
mapfile -t benchmark_sources < <(find "$circle/addon/lvgl/lvgl/demos/benchmark" -name '*.c' | sort)
widget_objects=()
benchmark_objects=()
cflags=()
for flag in "${demo_flags[@]}"; do
    case "$flag" in -fno-rtti|-fno-exceptions) ;; *) cflags+=("$flag");; esac
done
for source in "${widget_sources[@]}" "${benchmark_sources[@]}" "$circle/addon/lvgl/lvgl/src/font/lv_font_montserrat_26.c"; do
    obj="$work/$(basename "$source" .c).o"
    arm-none-eabi-gcc "${cflags[@]}" -c "$source" -o "$obj"
    case "$source" in */demos/widgets/*) widget_objects+=("$obj");; *) benchmark_objects+=("$obj");; esac
done
# V2 everywhere (user 2026-11-23): LED Blink, Arduino LVGL and Image View sketches are
# packed as V2 modules too (<prefix>BLINK / ALVGL / IMGVW), like Widgets and Benchmark.
for app in widgets benchmark blink ipcslider ardlvgl imgview radio wifiset settings; do
    case $app in
    widgets) sketch=LVGLWidgetsDemo; app_objects=("${widget_objects[@]}"); extra=() ;;
    benchmark) sketch=LVGLBenchmarkDemo; app_objects=("${widget_objects[@]}" "${benchmark_objects[@]}")
               extra=(-DXDOS_BENCHMARK_SKETCH) ;;
    blink) sketch=XappBlink; app_objects=()   # 0119: LED Blink runs in a window
           extra=(-DXDOS_LED_BLINK_SKETCH -DXDOS_SKETCH_WINDOW '-DXDOS_SKETCH_TITLE="LED Blink"'
                  -DXDOS_SKETCH_WIDTH=320 -DXDOS_SKETCH_HEIGHT=250) ;;
    ipcslider) sketch=XappIpcSlider; app_objects=()   # 0122: XdosIPC example (controls LED Blink)
           extra=(-DXDOS_SKETCH_WINDOW '-DXDOS_SKETCH_TITLE="IPC Slider"'
                  -DXDOS_SKETCH_WIDTH=380 -DXDOS_SKETCH_HEIGHT=250) ;;
    ardlvgl) sketch=XappLvgl; app_objects=(); extra=() ;;
    imgview) sketch=XappImageView; app_objects=(); extra=(-DXDOS_IMAGE_VIEW_SKETCH -I "$circle/addon") ;;
    radio) sketch=XappRadio; app_objects=()   # 0187: Internet Radio runs in a window
           extra=(-DXDOS_RADIO_SKETCH -DXDOS_SKETCH_WINDOW -DXDOS_SKETCH_SINGLE '-DXDOS_SKETCH_TITLE="Internet Radio"'
                  -DXDOS_SKETCH_WIDTH=880 -DXDOS_SKETCH_HEIGHT=560) ;;
    wifiset) sketch=XappWifi; app_objects=(); extra=(-DXDOS_WIFI_SKETCH -I "$circle/addon" -I "$sample") ;;
    settings) sketch=XappSettings; app_objects=(); extra=(-DXDOS_SETTINGS_SKETCH -I "$circle/addon" -I "$sample") ;;   # 0069   # 0040 Wi-Fi settings
    esac
    arm-none-eabi-g++ "${demo_flags[@]}" "${extra[@]}" -DRPIDUINO_LVGL_HOST_TIMER -x c++ -c "$src/../arduino-demos/$sketch/$sketch.ino" -o "$work/$app-sketch.o"
    arm-none-eabi-g++ "${demo_flags[@]}" "${extra[@]}" -c "$src/../tools/rc3-uart/sketch_xapp.cpp" -o "$work/$app-entry.o"
    arm-none-eabi-ld -r -o "$work/$app.o" "$work/$app-sketch.o" "$work/$app-entry.o" "${app_objects[@]}"
done
# R17: keep every name of the ABI export list in the kernel, used or not.
"${PACK_PYTHON:-python3}" "$tool/gen_exports.py" --keep "$src/abi-exports.txt" "$sample/xdos_abi_keep.c"
echo 'OBJS += xdos_abi_keep.o' >> "$sample/xapp-imports.mk"
echo 'OBJS += xdos_net.o' >> "$sample/xapp-imports.mk"   # R21 network API
echo 'OBJS += xdos_serial.o' >> "$sample/xapp-imports.mk"   # R22 console Serial API
echo 'OBJS += xdos_gpio.o' >> "$sample/xapp-imports.mk"   # R23 GPIO interrupts
echo 'OBJS += xdos_pwm.o' >> "$sample/xapp-imports.mk"   # R24 PWM (analogWrite)
echo 'OBJS += xdos_bus.o' >> "$sample/xapp-imports.mk"   # R25 I2C / SPI
echo 'OBJS += xdos_lang.o' >> "$sample/xapp-imports.mk"   # languages (LANG=)
echo 'OBJS += xdos_audio_viz.o' >> "$sample/xapp-imports.mk"   # music spectrum
echo 'OBJS += xdos_wifi.o' >> "$sample/xapp-imports.mk"   # 0041 Wi-Fi scan
echo 'OBJS += xdos_shell.o' >> "$sample/xapp-imports.mk"   # 0123 Terminal shell + console log
echo 'OBJS += xdos_tls_service.o' >> "$sample/xapp-imports.mk"   # 0129 TLS core service front end
arm-none-eabi-nm -u "$work/files.o" "$work/notepad.o" "$work/calculator.o" "$work/paint.o" "$work/terminal.o" "$work/video.o" "$work/music.o" "$work/browser.o" "$work/widgets.o" "$work/benchmark.o" "$work/blink.o" "$work/ipcslider.o" "$work/ardlvgl.o" "$work/imgview.o" "$work/radio.o" "$work/wifiset.o" "$work/settings.o" "$work/tlsd.o" "$work/doom.o" "$work/doomfull.o" | awk '$1=="U" {print "LDFLAGS += --undefined=" $2}' | sort -u >> "$sample/xapp-imports.mk"
# R20: debug console on the mini UART (GPIO14/15); PL011 left to the on-board Bluetooth.
cp "$src"/circle-lib/serial.cpp "$circle/lib/"
# Timeout fix (Claude 2026-11-24): vchiq_shim.c retried VCHIQ_RETRY forever with msleep(1);
# when the VideoCore stops answering (e.g. H.264 out of GPU memory) the whole system hung.
# Bound each retry loop (~2 s) so the caller gets an error instead.
"${PACK_PYTHON:-python3}" - "$circle/addon/vc4/vchiq/vchiq_shim.c" <<'PYSHIM'
import sys
p=sys.argv[1]; s=open(p).read()
old="\twhile (status == VCHIQ_RETRY) {\n\t\tmsleep(1);"
new="\tfor (int xdos_tries = 0; status == VCHIQ_RETRY && xdos_tries < 2000; ++xdos_tries) {\n\t\tmsleep(1);"
n=s.count(old)
if n!=3 and new not in s: sys.exit("vchiq_shim.c: expected 3 retry loops, found %d" % n)
open(p,'w').write(s.replace(old,new))
PYSHIM
# 0090 (Codex review 2026-11-25): the slot / quota waits in vchiq_core.c stay unbounded in
# normal builds. A timed-out wait returns VCHIQ_RETRY, and the khronos GLES RPC
# (khrn_client_rpc_linux.c) ignores that status, drops the message and then waits forever
# (0037 mode 4 hang). Only XDOS_VCFAULT=1 test builds keep the bounded waits for diagnosis.
if [ "${XDOS_VCFAULT:-0}" = 1 ]; then
"${PACK_PYTHON:-python3}" - "$circle/addon/vc4/vchiq/vchiq_core.c" <<'PYCORE'
import sys
p=sys.argv[1]; s=open(p).read()
if "xdos_down_timeout" not in s:
    helper = ("\n/* XDOS: bounded wait (VideoCore not answering must not hang the system). */\n"
              "static int xdos_down_timeout(struct semaphore *sem, unsigned ms)\n{\n"
              "\tunsigned i;\n\tfor (i = 0; i < ms; i++) {\n\t\tif (down_trylock(sem) == 0)\n\t\t\treturn 0;\n"
              "\t\tmsleep(1);\n\t}\n\treturn -1;\n}\n")
    marker = "static inline void"
    i = s.index(marker)
    s = s[:i] + helper + "\n" + s[i:]
    for target in ("down_interruptible(\n\t\t\t\t&state->slot_available_event)",
                   "down_interruptible(&state->data_quota_event)",
                   "down_interruptible(&service_quota->quota_event)"):
        if target not in s: sys.exit("vchiq_core.c: missing " + repr(target))
        s = s.replace(target, target.replace("down_interruptible(", "xdos_down_timeout(").replace(")", ", 2000)", 1) if False else
                      "xdos_down_timeout(" + target.split("(",1)[1].rstrip(")").strip() + ", 2000)")
    open(p,'w').write(s)
PYCORE
fi
# 0089 test build only (XDOS_VCFAULT=1): fault injection for the 0037 timeouts. UART
# "VCFAULT 1 n" makes the n-th next VCHIQ shim call see VCHIQ_RETRY until its bounded
# loop gives up (one episode, then off); "VCFAULT 2 n" makes the next core slot/quota
# wait time out. "VCFAULT" prints the counters. Normal builds are unchanged.
if [ "${XDOS_VCFAULT:-0}" = 1 ]; then
"${PACK_PYTHON:-python3}" - "$circle/addon/vc4/vchiq/vchiq_shim.c" "$circle/addon/vc4/vchiq/vchiq_core.c" <<'PYFAULT'
import sys, re
shim, core = sys.argv[1], sys.argv[2]
s = open(shim).read()
if "xdos_vchiq_fault_mode" not in s:
    hdr = ("\n/* XDOS 0089 fault injection (test build). */\n"
           "volatile int xdos_vchiq_fault_mode, xdos_vchiq_fault_after;\n"
           "volatile unsigned xdos_vchiq_fault_hits, xdos_vchiq_retry_exhausted, xdos_vchiq_wait_timeouts;\n"
           "volatile unsigned xdos_vchiq_fault_ms;\n"
           "static int xdos_fault_armed(void)\n{\n\tif (xdos_vchiq_fault_mode != 1) return 0;\n"
           "\tif (xdos_vchiq_fault_after > 0) { xdos_vchiq_fault_after--; return 0; }\n\treturn 1;\n}\n")
    i = s.index("\nint32_t vchi_msg_queue")
    i = s.rfind("/*****", 0, i)                  # before the function's comment block
    s = s[:i] + hdr + s[i:]
    n = 0
    for fn in ("vchiq_queue_message", "vchiq_bulk_receive", "vchiq_bulk_transmit"):
        # first call: armed -> pretend the VideoCore did not take it
        pat = re.compile(r"(\tstatus = " + fn + r"\([^;]*\);\n)(\n\t/\*)", re.S)
        m = pat.search(s)
        if not m: sys.exit("shim: first call of " + fn + " not found")
        s = s[:m.end(1)] + "\tint xdos_fault = xdos_fault_armed();\n\tif (xdos_fault) { status = VCHIQ_RETRY; xdos_vchiq_fault_hits++; }\n" + s[m.end(1):]
        # loop: keep failing while this episode is active, count exhaustion, end the episode
        pat2 = re.compile(r"(for \(int xdos_tries = 0; status == VCHIQ_RETRY && xdos_tries < 2000; \+\+xdos_tries\) \{\n\t\tmsleep\(1\);\n\t\tstatus = )(" + fn + r"\([^;]*\);)(\n\t\})", re.S)
        m = pat2.search(s)
        if not m: sys.exit("shim: retry loop of " + fn + " not found")
        s = s[:m.start(2)] + "xdos_fault ? VCHIQ_RETRY : " + s[m.start(2):m.end(3)] + \
            "\n\tif (xdos_fault) { xdos_vchiq_fault_mode = 0; xdos_vchiq_fault_ms = 2000; }" + \
            "\n\tif (status == VCHIQ_RETRY) xdos_vchiq_retry_exhausted++;" + s[m.end(3):]
        n += 1
    s = s.replace("volatile unsigned xdos_vchiq_fault_ms;\n", "volatile unsigned xdos_vchiq_fault_ms;\nvoid *volatile xdos_vchiq_last_caller;\nvolatile int xdos_vchiq_trace;\n", 1)
    for fn in ("vchi_msg_queue", "vchi_bulk_queue_receive", "vchi_bulk_queue_transmit"):
        m = re.search(r"\nint32_t " + fn + r"\([^)]*\)\n\{\n", s, re.S)
        if not m: sys.exit("shim: function " + fn + " not found")
        s = s[:m.end()] + "\txdos_vchiq_last_caller = __builtin_return_address(0);\n" + s[m.end():]
    s = s.replace("\tif (status == VCHIQ_RETRY) xdos_vchiq_retry_exhausted++;",
        "\tif (status == VCHIQ_RETRY) xdos_vchiq_retry_exhausted++;\n"
        "\tif (xdos_vchiq_trace > 0) { xdos_vchiq_trace--; xdos_video_log(\"[VCFAULT] shim call from %p -> status %d\\n\", __builtin_return_address(0), (int)status); }")
    if "xdos_video_log(const" not in s: s = "extern void xdos_video_log(const char *format, ...);\n" + s
    open(shim, "w").write(s)
c = open(core).read()
if "xdos_vchiq_wait_timeouts" not in c:
    old = "\tunsigned i;\n\tfor (i = 0; i < ms; i++) {"
    if old not in c: sys.exit("core: xdos_down_timeout body not found")
    c = c.replace(old, "\tunsigned i;\n"
        "\tif (xdos_vchiq_fault_mode == 2) {\n\t\tif (xdos_vchiq_fault_after > 0) xdos_vchiq_fault_after--;\n"
        "\t\telse { xdos_vchiq_fault_mode = 0; msleep(ms); xdos_vchiq_wait_timeouts++; xdos_vchiq_fault_ms = ms; return -1; }\n\t}\n"
        "\tfor (i = 0; i < ms; i++) {")
    c = c.replace("static int xdos_down_timeout(", "extern volatile int xdos_vchiq_fault_mode, xdos_vchiq_fault_after;\n"
        "extern volatile unsigned xdos_vchiq_wait_timeouts, xdos_vchiq_fault_ms;\nstatic int xdos_down_timeout(", 1)
    for ret in ("\t\tif (down_trylock(sem) == 0)\n\t\t\treturn 0;",):
        pass
    # 0089b: modes 3/4/5 force one entry into the slot / data-quota / service-quota wait
    # branch (the wait itself then times out), so each bounded wait is reached on demand.
    c = c.replace("\tif (xdos_vchiq_fault_mode == 2) {", "\tif (xdos_force_timeout) { xdos_force_timeout = 0; msleep(ms); xdos_vchiq_wait_timeouts++; xdos_vchiq_fault_ms = ms; return -1; }\n\tif (xdos_vchiq_fault_mode == 2) {", 1)
    c = c.replace("extern volatile int xdos_vchiq_fault_mode, xdos_vchiq_fault_after;\n",
        "extern volatile int xdos_vchiq_fault_mode, xdos_vchiq_fault_after;\nextern volatile unsigned xdos_vchiq_fault_hits;\n"
        "static volatile int xdos_force_timeout;\n"
        "static int xdos_inject(int m)\n{\n\tif (xdos_vchiq_fault_mode != m) return 0;\n"
        "\tif (xdos_vchiq_fault_after > 0) { xdos_vchiq_fault_after--; return 0; }\n"
        "\txdos_vchiq_fault_mode = 0; xdos_force_timeout = 1; xdos_vchiq_fault_hits++; return 1;\n}\n", 1)
    for old, new in (
        ("\t\tif (down_trylock(&state->slot_available_event) != 0) {",
         "\t\tif ((is_blocking && xdos_inject(3)) || down_trylock(&state->slot_available_event) != 0) {"),
        ("\t\twhile ((tx_end_index != state->previous_data_index) &&\n\t\t\t(state->data_use_count == state->data_quota)) {",
         "\t\twhile (((tx_end_index != state->previous_data_index) &&\n\t\t\t(state->data_use_count == state->data_quota)) || xdos_inject(4)) {"),
        ("\t\twhile ((service_quota->message_use_count ==\n\t\t\t\tservice_quota->message_quota) ||",
         "\t\twhile (xdos_inject(5) || (service_quota->message_use_count ==\n\t\t\t\tservice_quota->message_quota) ||")):
        if old not in c: sys.exit("core: injection point missing: " + old[:50])
        c = c.replace(old, new, 1)
    # 0089c: say on the UART where an injected wait starts and ends, and who queued the
    # message (shim caller address), so a hang can be located from the last lines.
    c = c.replace("\tif (xdos_force_timeout) { xdos_force_timeout = 0; msleep(ms); xdos_vchiq_wait_timeouts++; xdos_vchiq_fault_ms = ms; return -1; }",
        "\tif (xdos_force_timeout) { xdos_force_timeout = 0;\n"
        "\t\txdos_video_log(\"[VCFAULT] forced wait %u ms, shim caller %p\\n\", ms, xdos_vchiq_last_caller);\n"
        "\t\tmsleep(ms); xdos_vchiq_wait_timeouts++; xdos_vchiq_fault_ms = ms; xdos_vchiq_trace = 20;\n"
        "\t\txdos_video_log(\"[VCFAULT] forced wait over, returning timeout\\n\");\n\t\treturn -1; }", 1)
    c = c.replace("extern volatile unsigned xdos_vchiq_fault_hits;\n", "extern volatile unsigned xdos_vchiq_fault_hits;\nextern void *volatile xdos_vchiq_last_caller;\nextern volatile int xdos_vchiq_trace;\n", 1)
    if "xdos_video_log(const" not in c: c = "extern void xdos_video_log(const char *format, ...);\n" + c
    # 0089d (Codex 05:44): show whether a caller then blocks in queue_message_sync's
    # remote_event_wait(&local->sync_release) (unbounded down) during the trace window.
    old = "\tremote_event_wait(&local->sync_release);"
    if old not in c: sys.exit("core: sync_release wait missing")
    c = c.replace(old, "\tif (xdos_vchiq_trace > 0) xdos_video_log(\"[VCFAULT] sync_release wait enter (msgid %x)\", msgid);\n"
        + old + "\n\tif (xdos_vchiq_trace > 0) xdos_video_log(\"[VCFAULT] sync_release wait done\");", 1)
    # count real (not injected) timeouts too
    c = c.replace("\t\tmsleep(1);\n\t}\n\treturn -1;\n}", "\t\tmsleep(1);\n\t}\n\txdos_vchiq_wait_timeouts++;\n\treturn -1;\n}", 1)
    open(core, "w").write(c)
print("fault injection applied")
PYFAULT
fi
# 0091 (user 2026-11-25 10:03: production, default XDOS_LV_DIRECT=2; 0 turns it off): LVGL renders straight into two
# framebuffer pages and flips with SetVirtualOffset (mode 1 NC / mode 2 WB framebuffer).
XDOS_LV_DIRECT=${XDOS_LV_DIRECT:-2}
# 0094: no Circle page-table change any more; lvgl_direct.py remaps only the framebuffer.
# 0110 (user 2026-11-25 18:03): XDOS_LV_PAGES=3: three framebuffer pages for the LVGL direct
# flip. 0112 (Codex 19:24): Circle keeps two pages for every double-buffered caller; the
# kernel opts in with CBcmFrameBuffer::SetDoubleBufferedPages (3) (XDOS_FB_PAGES=3), and if
# the firmware refuses three pages Initialize() retries with two. Default 2.
# 0113 (user 2026-11-25 19:55: FVTRI4 accepted): three pages are the default.
XDOS_LV_PAGES=${XDOS_LV_PAGES:-3}
export XDOS_LV_PAGES
# 0113 (Codex 18:34): UART test commands (FLASH) only in test builds: XDOS_TESTCMDS=1.
XDOS_TESTCMDS=${XDOS_TESTCMDS:-0}
"${PACK_PYTHON:-python3}" - "$circle/include/circle/bcmframebuffer.h" "$circle/lib/bcmframebuffer.cpp" <<'PYPAGES'
import sys
h, c = sys.argv[1], sys.argv[2]
s = open(h).read()
old = "\tboolean Initialize (void);\n"
if s.count(old) != 1: sys.exit("bcmframebuffer.h: Initialize not found")
s = s.replace(old, old + "\n\t/// \\brief XDOS: pages of a double-buffered framebuffer created after this call\n"
              "\t/// \\param nPages 2 (default) or 3; Initialize() falls back to 2 if 3 are refused\n"
              "\tstatic void SetDoubleBufferedPages (unsigned nPages);\n", 1)
old = "\tstatic const TBcmFrameBufferInitTags s_InitTags;\n"
if s.count(old) != 1: sys.exit("bcmframebuffer.h: s_InitTags not found")
s = s.replace(old, old + "\tstatic unsigned s_nDoubleBufferedPages;\t// XDOS\n", 1)
open(h, "w").write(s)
s = open(c).read()
old = "m_nVirtualHeight = m_nHeight * (1 + bDoubleBuffered);"
if s.count(old) != 1: sys.exit("bcmframebuffer.cpp: virtual height line not found")
s = s.replace(old, "m_nVirtualHeight = m_nHeight * (bDoubleBuffered ? s_nDoubleBufferedPages : 1);\t// XDOS: 2 unless opted in", 1)
old = "boolean CBcmFrameBuffer::Initialize (void)\n{"
if s.count(old) != 1: sys.exit("bcmframebuffer.cpp: Initialize not found")
s = s.replace(old, """unsigned CBcmFrameBuffer::s_nDoubleBufferedPages = 2;

void CBcmFrameBuffer::SetDoubleBufferedPages (unsigned nPages)
{
	s_nDoubleBufferedPages = nPages == 3 ? 3 : 2;
}

boolean CBcmFrameBuffer::Initialize (void)
{
	// XDOS: a three-page request the firmware refuses is retried with two pages
	if (m_nVirtualHeight > 2 * m_nHeight && m_nVirtualHeight == 3 * m_nHeight)
	{
		const unsigned nThree = m_nVirtualHeight;
		if (InitializeTags ())
		{
			return TRUE;
		}
		memcpy (&m_InitTags, &s_InitTags, sizeof s_InitTags);
		m_InitTags.SetPhysWidthHeight.nWidth  = m_nWidth;
		m_InitTags.SetPhysWidthHeight.nHeight = m_nHeight;
		m_InitTags.SetVirtWidthHeight.nWidth  = m_nVirtualWidth;
		m_InitTags.SetVirtWidthHeight.nHeight = nThree / 3 * 2;
		m_InitTags.SetDepth.nValue            = m_nDepth;
		m_nVirtualHeight = nThree / 3 * 2;
	}
	return InitializeTags ();
}

boolean CBcmFrameBuffer::InitializeTags (void)
{""", 1)
open(c, "w").write(s)
s = open(h).read()
old = "\tstatic void SetDoubleBufferedPages (unsigned nPages);\n"
s = s.replace(old, old + "\nprivate:\n\tboolean InitializeTags (void);\t// XDOS: the original Initialize()\npublic:\n", 1)
open(h, "w").write(s)
print("framebuffer: SetDoubleBufferedPages available")
PYPAGES
echo "CFLAGS += -DXDOS_FB_PAGES=$XDOS_LV_PAGES -DXDOS_TESTCMDS=$XDOS_TESTCMDS" >> "$sample/Makefile"
make -C "$circle/addon/vc4/vchiq" -j4
"${PACK_PYTHON:-python3}" "$src/patches/lan7800_burst.py" "$circle/lib/usb/lan7800.cpp"   # 0128 multi-frame bulk-in
if [ "${XDOS_LAN_BIR:-0}" = 1 ]; then   # test only: empty bulk-in NAKs (freezes USB mouse/keyboard, 0150)
  sed -i 's/^#define XDOS_LAN_BIR 0$/#define XDOS_LAN_BIR 1/' "$circle/lib/usb/lan7800.cpp"
  grep -q '^#define XDOS_LAN_BIR 1$' "$circle/lib/usb/lan7800.cpp"
fi
"${PACK_PYTHON:-python3}" "$src/patches/irq_count.py" "$circle/lib/interrupt.cpp"   # 0139 per-IRQ counters
"${PACK_PYTHON:-python3}" "$src/patches/sched_wake_race.py" "$circle/lib/sched/scheduler.cpp"   # 0170 event Set() vs timed-out wait: the 2026-11-28 freezes
make -C "$circle/lib/sched" -j4
make -C "$circle/lib" -j4
if [ "${XDOS_NO_USBFO:-0}" = 1 ]; then   # A/B test build: no 0139 (only its counters, all 0)
  "${PACK_PYTHON:-python3}" - "$circle/lib/usb/dwhcidevice.cpp" <<'PYEOF'
import sys
p=sys.argv[1]; s=open(p,encoding='latin-1').read()
a="#include <assert.h>\n"
s=s.replace(a,a+'extern "C" { volatile unsigned xdos_usb_fo_fix, xdos_usb_fo_n, xdos_usb_done[4][2], xdos_usb_lastfail, xdos_usb_lastst, xdos_usb_site; }\n',1)
open(p,'w',encoding='latin-1').write(s)
PYEOF
else
"${PACK_PYTHON:-python3}" "$src/patches/usb_periodic_overrun.py" "$circle/lib/usb/dwhcidevice.cpp"   # 0139 periodic IN frame overrun re-poll
fi
make -C "$circle/lib/usb" -j4
"${PACK_PYTHON:-python3}" "$src/patches/sdhost_dma.py" "$circle/addon/SDCard/sdhost.h" "$circle/addon/SDCard/sdhost.cpp"   # 0132 SD data by DMA
"${PACK_PYTHON:-python3}" "$src/patches/sd_dma_narrow.py" "$circle/include/circle/dmachannel.h" "$circle/addon/SDCard/sdhost.cpp"   # 0143 32-bit source for SD DMA writes
"${PACK_PYTHON:-python3}" "$src/patches/sd_yield.py" "$circle/addon/fatfs/ffsystem.cpp" "$circle/addon/SDCard/mmchost.cpp"   # 0133 yield during SD transfers
if [ "${XDOS_SD_HS:-1}" = 1 ]; then   # 0154 O1: SD card high speed (CMD6 SDR25, 50 MHz) like Linux; Circle ships it commented out
  "${PACK_PYTHON:-python3}" "$src/patches/sd_highspeed.py" "$circle/addon/SDCard/emmc.cpp" "$circle/addon/SDCard/sdhost.cpp"
else
  "${PACK_PYTHON:-python3}" - "$circle/addon/SDCard/sdhost.cpp" <<'PYEOF'
import sys
p=sys.argv[1]; s=open(p,encoding='latin-1').read()
s=s.replace("#include <circle/",'extern "C" { volatile unsigned xdos_sd_hs, xdos_sd_clock; }\n#include <circle/',1)
open(p,'w',encoding='latin-1').write(s)
PYEOF
fi
make -C "$circle/addon/SDCard" -j4
"${PACK_PYTHON:-python3}" "$src/patches/ff_multicluster.py" "$circle/addon/fatfs/ff.c"   # 0156 SD requests across contiguous clusters
"${PACK_PYTHON:-python3}" "$src/patches/diskio_readahead.py" "$circle/addon/fatfs/diskio.cpp"   # 0165 read-ahead cache for small sequential reads
make -C "$circle/addon/fatfs" -j4
cp "$src"/circle-net/*.cpp "$circle/lib/net/"
"${PACK_PYTHON:-python3}" "$src/patches/net_port_random.py" "$circle/lib/net/transportlayer.cpp"   # 0144 random first ephemeral port
"${PACK_PYTHON:-python3}" "$src/patches/tcp_window.py" "$circle/lib/net/tcpconnection.cpp"   # 0074 TCP window 40 segments
make -C "$circle/lib/net" -j4
"${PACK_PYTHON:-python3}" "$src/patches/lvgl_click_latch.py" "$circle/addon/lvgl/lvgl.cpp"   # 0062 quick clicks
"${PACK_PYTHON:-python3}" "$src/patches/lvgl_rotation.py" "$circle/addon/lvgl/lvgl.cpp"   # 0068 GPU rotation
[ "$XDOS_LV_DIRECT" != 0 ] && "${PACK_PYTHON:-python3}" "$src/patches/lvgl_direct.py" "$circle/addon/lvgl/lvgl.cpp" "$XDOS_LV_DIRECT"   # 0091 test
# LVGL tuning (C15 A/B, 0065): partial buffer 192 rows (was 64) and simple layer buffer
# 2 MiB (was 512 KiB). Benchmark 1080p avg 42 -> 49 fps; screen-sized text 10 -> 21,
# rotated ARGB images 27 -> 52, labels 38 -> 56. Override with XDOS_P0_ROWS / XDOS_LAYER_KB.
XDOS_P0_ROWS=${XDOS_P0_ROWS:-192}
XDOS_LAYER_KB=${XDOS_LAYER_KB:-2048}
if [ -n "${XDOS_P0_ROWS:-}" ]; then
    sed -i -E "s/^#define XDOS_P0_BUFFER_ROWS [0-9]+/#define XDOS_P0_BUFFER_ROWS ${XDOS_P0_ROWS}/" "$circle/addon/lvgl/lvgl.cpp"
    sed -i -E "s/^XDOS_BUFFER_ROWS \?= [0-9]+/XDOS_BUFFER_ROWS ?= ${XDOS_P0_ROWS}/" "$sample/Makefile"
    grep -q "^#define XDOS_P0_BUFFER_ROWS ${XDOS_P0_ROWS}\$" "$circle/addon/lvgl/lvgl.cpp"
fi
# 0066: 4 LVGL tiles per refresh, so one large draw task (full-screen text, a screen-wide
# overlay) is split across the 4 draw units. Benchmark: screen-sized text 21 -> 35 fps,
# containers with overlay 20 -> 27, average 49 -> 50. XDOS_TILES=1 restores the old way.
XDOS_TILES=${XDOS_TILES:-4}
if [ -n "${XDOS_TILES:-}" ]; then
    sed -i -E "s/lv_display_set_tile_cnt \(display,1\);/lv_display_set_tile_cnt (display,${XDOS_TILES});/" "$circle/addon/lvgl/lvgl.cpp"
    grep -q "lv_display_set_tile_cnt (display,${XDOS_TILES});" "$circle/addon/lvgl/lvgl.cpp"
fi
if [ -n "${XDOS_LAYER_KB:-}" ]; then
    sed -i -E "s/^(#define LV_DRAW_LAYER_SIMPLE_BUF_SIZE +)\([0-9]+ \* 1024\)/\1(${XDOS_LAYER_KB} * 1024)/" "$circle/addon/lvgl/lv_conf.h"
    grep -q "LV_DRAW_LAYER_SIMPLE_BUF_SIZE *(${XDOS_LAYER_KB} \* 1024)" "$circle/addon/lvgl/lv_conf.h"
fi
cp "$src"/circle-lvgl/*.cpp "$circle/addon/lvgl/"   # R16-B: core lending limit, sleep/time API
make -C "$circle/addon/lvgl" -j4
# 0039 Wi-Fi (user 2026-11-24 "增加WIFI 支援"): onboard BCM43455 via Circle addon/wlan
# + hostap wpa_supplicant (WPA2-PSK). XDOS_WIFI=0 builds the wired-only kernel as before.
# The kernel tries Wi-Fi only when no Ethernet link comes up; firmware is read from
# SD:/firmware/, credentials from SD:/wpa_supplicant.conf. SD stays on SDHOST (Circle
# default USE_SDHOST), which leaves the EMMC controller to the WLAN chip.
if [ "${XDOS_WIFI:-1}" = 1 ]; then
    # 0044: "up" control command (WLC_UP), so the radio can be put in standby with "down"
    # after a scan on Ethernet and woken again for the next scan.
    "${PACK_PYTHON:-python3}" - "$circle/addon/wlan/ether4330.c" <<'PYWLAN'
import sys
p=sys.argv[1]; s=open(p).read()
for a,b in [("\tCMdown,\n","\tCMdown,\n\tCMup,\n"),
            ('\t{CMdown,\t"down", 1},\n','\t{CMdown,\t"down", 1},\n\t{CMup,\t"up", 1},\n'),
            ("\tcase CMdown:\n","\tcase CMup:\n\t\twlcmdint(ctlr, 2, 0);\t\t/* UP (XDOS 0044) */\n\t\tbreak;\n\tcase CMdown:\n")]:
    if s.count(a)!=1: sys.exit("ether4330.c: missing "+repr(a))
    s=s.replace(a,b)
open(p,'w').write(s)
PYWLAN
    # XDOS_WLAN_VERBOSE=1: show the WLAN driver's own messages (LogDebug) as warnings.
    if [ "${XDOS_WLAN_VERBOSE:-0}" = 1 ]; then sed -i 's/LogDebug/LogWarning/' "$circle/addon/wlan/p9util.cpp" "$circle/addon/wlan/hostap/src/utils/os_circle.cpp"; sed -i 's/^int wpa_debug_level = MSG_INFO;/int wpa_debug_level = MSG_DEBUG;/' "$circle/addon/wlan/hostap/src/utils/wpa_debug_circle.c"; sed -i 's/params.wpa_debug_level = MSG_INFO;/params.wpa_debug_level = MSG_DEBUG;/' "$circle/addon/wlan/hostap/wpa_supplicant/main_circle.cpp"; "${PACK_PYTHON:-python3}" "$src/patches/wlan_quiet_bss.py" "$circle/addon/wlan/hostap/wpa_supplicant/bss.c"; fi
    "${PACK_PYTHON:-python3}" "$src/patches/wlan_cap.py" "$circle/addon/wlan/ether4330.c"   # 0061 firmware ver/cap
    # 0071: SDIO high speed (50 MHz) for Wi-Fi; XDOS_WLAN_HS=0 keeps 25 MHz.
    "${PACK_PYTHON:-python3}" "$src/patches/wpa_key_after_eapol.py" "$circle/addon/wlan/hostap/src/drivers/driver_circle.cpp"   # 0073 EAPOL 4/4 before txkey
    "${PACK_PYTHON:-python3}" "$src/patches/wpa_reload.py" "$circle/addon/wlan/hostap/wpa_supplicant/main_circle.cpp"   # 0072 reconnect without restart
    # 0073: Wi-Fi driver counters for the [WLAN] UART line (XDOS_WLAN_STATS=0 leaves them out).
    if [ "${XDOS_WLAN_STATS:-1}" = 1 ]; then "${PACK_PYTHON:-python3}" "$src/patches/wlan_stats.py" "$circle/addon/wlan/ether4330.c" "$circle/addon/wlan/emmc.c"; fi
    "${PACK_PYTHON:-python3}" "$src/patches/wlan_rx_event.py" "$circle/addon/wlan/bcm4343.cpp"   # 0138 Wi-Fi rx wakes the net task
    "${PACK_PYTHON:-python3}" "$src/patches/wlan_card_irq.py" "$circle/addon/wlan/emmc.c"   # 0137 Wi-Fi card interrupt fix (WIFI_SDIO_IRQ_ZH.md)
    if [ "${XDOS_WLAN_IRQ_DIAG:-0}" = 1 ]; then "${PACK_PYTHON:-python3}" "$src/patches/wlan_irq_diag.py" "$circle/addon/wlan/ether4330.c" "$circle/addon/wlan/emmc.c"; fi   # 0131 diagnosis (XDOS_WLAN_IRQ_DIAG=1)
    "${PACK_PYTHON:-python3}" "$src/patches/p9_irq_wait.py" "$circle/addon/wlan/p9proc.h" "$circle/addon/wlan/p9proc.cpp"   # 0131 interrupt wakeup, no polling
    if [ "${XDOS_WLAN_HS:-1}" = 1 ]; then "${PACK_PYTHON:-python3}" "$src/patches/wlan_sdio_hs.py" "$circle/addon/wlan/emmc.c"; fi
    make -C "$circle/addon/wlan" -j4
    make -C "$circle/addon/wlan/hostap/wpa_supplicant" -f Makefile.circle -j4
    sed -i -E 's/^override XDOS_WIFI := 0$/override XDOS_WIFI := 1/' "$sample/Makefile"
    grep -q '^override XDOS_WIFI := 1$' "$sample/Makefile"
fi
make -C "$sample" -j4
# R17: second link with the export table, so kernel-independent XAPPs can bind
# their imports at load time. The table references every exported symbol.
"${PACK_PYTHON:-python3}" "$tool/gen_exports.py" "$sample/kernel8-32.elf" "$sample/xdos_exports.c" --require "$src/abi-exports.txt"
sed -i '/xdos_abi_keep.o/d' "$sample/xapp-imports.mk"   # the export table now keeps them
echo 'OBJS += xdos_exports.o' >> "$sample/xapp-imports.mk"
make -C "$sample" -j4
cp "$sample/kernel8-32.img" "$out/$tag.IMG"
cp "$sample/kernel8-32.elf" "$out/kernel8-32.elf"
PYTHONPATH="$tool" "${PACK_PYTHON:-python3}" - "$work" "$out" "$tag" "$prefix" <<'PY'
from pathlib import Path
import sys
import xapp_v2_pack as packer
work,out=map(Path,sys.argv[1:3])
tag,prefix=sys.argv[3:5]
symbols=packer.kernel_symbols(out/'kernel8-32.elf')
import os
# R17: kernel-independent modules by default; XDOS_XAPP_BOUND=1 packs bound ones as before.
kinds=None if os.environ.get('XDOS_XAPP_BOUND')=='1' else packer.kernel_symbol_kinds(out/'kernel8-32.elf')
fp=packer.kernel_fingerprint(symbols,out/(tag+'.IMG'))
for source,target in [('files',prefix+'FILES.XAPP'),('notepad',prefix+'NOTE.XAPP'),('calculator',prefix+'CALC.XAPP'),('paint',prefix+'PAINT.XAPP'),('terminal',prefix+'TERM.XAPP'),('video',prefix+'VIDEO.XAPP'),('music',prefix+'MUSIC.XAPP'),('browser',prefix+'BROWSE.XAPP'),('widgets',prefix+'WIDGET.XAPP'),('benchmark',prefix+'BENCH.XAPP'),('blink',prefix+'BLINK.XAPP'),('ipcslider',prefix+'IPCSL.XAPP'),('ardlvgl',prefix+'ALVGL.XAPP'),('imgview',prefix+'IMGVW.XAPP'),('radio',prefix+'RADIO.XAPP'),('wifiset',prefix+'WIFI.XAPP'),('settings',prefix+'SET.XAPP'),('tlsd',prefix+'TLS.XAPP'),('doom',prefix+'DOOM.XAPP'),('doomfull',prefix+'DOOMF.XAPP')]:
    packer.SLOT_BYTES=(768 if source in ('benchmark','doom','doomfull') else 320)*1024   # 0125: Browser + mbedTLS fits 320 KiB (-Os)
    print(target, packer.pack([work/(source+'.o')],symbols,fp,out/target,kinds=kinds))
PY
# 0122: desktop shortcut for the IPC example (moved to SD:/XDOS/APPS at boot).
printf '[Application]\r\nName=Doom\r\nExec=SD:/XDOS/INBOX/%sDOOM.XAPP\r\nABI=2\r\nArch=armv7-a32\r\nScreen=Window\r\n' "$prefix" > "$out/DOOM.APP"   # 0169
printf '[Application]\r\nName=Doom Full\r\nExec=SD:/XDOS/INBOX/%sDOOMF.XAPP\r\nABI=2\r\nArch=armv7-a32\r\nScreen=Window\r\n' "$prefix" > "$out/DOOMF.APP"   # 0173 full screen (HVS overlay)
printf '[Application]\r\nName=IPC Slider\r\nExec=SD:/XDOS/INBOX/%sIPCSL.XAPP\r\nABI=2\r\nArch=armv7-a32\r\nScreen=Window\r\n' "$prefix" > "$out/IPCSL.APP"
(cd "$out" && sha256sum "$tag.IMG" "$prefix"*.XAPP IPCSL.APP DOOM.APP DOOMF.APP > SHA256SUMS.txt)
