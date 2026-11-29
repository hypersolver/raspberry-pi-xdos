#!/usr/bin/env bash
# C15-8: build the XDOS Traditional Chinese LVGL fonts (SD:/XDOS/FONTS/XDOS-TC16.bin, XDOS-TC20.bin).
# Source: Noto Sans TC Regular 2.004 (Adobe / Google, SIL Open Font License 1.1).
# Output is a converted subset = an OFL "Modified Version": it must keep the OFL and the
# copyright notice next to it, must not be sold on its own, and must not be named with the
# Reserved Font Name "Source" (so it is called XDOS-TC, not Source Han / 思源).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$here/out}
work=$(mktemp -d)
mkdir -p "$out"
cd "$work"
npm install --no-save lv_font_conv@1.5.2 >/dev/null
curl -sSL -o NotoSansTC-Regular.otf \
  https://raw.githubusercontent.com/notofonts/noto-cjk/main/Sans/SubsetOTF/TC/NotoSansTC-Regular.otf
python3 "$here/make_charset.py"           # Big5 level-1 (5401) + punctuation -> charset.txt
for px in 16 20; do
  node node_modules/lv_font_conv/lv_font_conv.js --font NotoSansTC-Regular.otf \
    --range 0x20-0x7E --symbols "$(cat charset.txt)" --size $px --bpp 4 \
    --format bin --no-compress -o "$out/XDOS-TC$px.bin"
done
cp "$here/OFL.txt" "$out/OFL.txt"
cp "$here/FONTS-README.txt" "$out/README.txt"
(cd "$out" && sha256sum XDOS-TC16.bin XDOS-TC20.bin > SHA256SUMS.txt)
rm -rf "$work"
echo "fonts in $out"
