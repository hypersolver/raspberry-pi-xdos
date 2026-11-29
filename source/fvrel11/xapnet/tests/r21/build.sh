#!/usr/bin/env bash
# Build the R21 network test XAPP: <prefix>NET.XAPP.
# usage: build.sh <circle tree used for the kernel> <kernel out dir with <tag>.IMG + kernel8-32.elf> <tag> <prefix>
set -euo pipefail
circle=$1; out=$2; tag=$3; prefix=$4
here=$(cd "$(dirname "$0")" && pwd)
sample=$circle/sample/xdos-sdboot
tool="$here/../../xappv2-tools"
work=$(mktemp -d)
flags=(-Os -mcpu=cortex-a53 -marm -mfloat-abi=hard -mfpu=neon-vfpv4 -ffreestanding -ffunction-sections
       -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables -mword-relocations
       -DRASPPI=3 -DAARCH=32 -DLV_CONF_INCLUDE_SIMPLE -I "$circle/addon/lvgl/lvgl" -I "$circle/addon/lvgl"
       -I "$circle/include" -I "$circle/addon" -I "$sample" -I "$here/../../kernel" -Wall -Wextra)
arm-none-eabi-gcc "${flags[@]}" -c "$here/netdemo.c" -o "$work/net.o"
PYTHONPATH="$tool" python3 - "$work" "$out" "$tag" "$prefix" <<'PY'
from pathlib import Path
import os, sys
import xapp_v2_pack as packer
work, out = map(Path, sys.argv[1:3]); tag, prefix = sys.argv[3:5]
symbols = packer.kernel_symbols(out / 'kernel8-32.elf')
fp = packer.kernel_fingerprint(symbols, out / (tag + '.IMG'))
kinds = None if os.environ.get('XDOS_XAPP_BOUND') == '1' else packer.kernel_symbol_kinds(out / 'kernel8-32.elf')
print(prefix + 'NET.XAPP', packer.pack([work / 'net.o'], symbols, fp, out / (prefix + 'NET.XAPP'), kinds=kinds))
PY
