#!/bin/sh
# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

# Regenerates components/muse/fonts/muse_font_cjk_jp_16.c: Noto Sans JP
# Medium at 16 px, 4 bpp, for CJK punctuation, kana, the characters of
# JIS X 0208 and the fullwidth forms. Needs curl, python3 (with
# fontTools) and npx.
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="$HERE/components/muse/fonts/muse_font_cjk_jp_16.c"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

curl -fsSL -o "$TMP/noto-jp.otf" \
    "https://github.com/notofonts/noto-cjk/raw/main/Sans/SubsetOTF/JP/NotoSansJP-Medium.otf"
JIS=$(python3 - "$TMP/noto-jp.otf" <<'PY'
import sys
from fontTools.ttLib import TTFont
cmap = TTFont(sys.argv[1]).getBestCmap()
cps = set()
for hi in range(0xA1, 0xFF):
    for lo in range(0xA1, 0xFF):
        try:
            cps.add(ord(bytes([hi, lo]).decode("euc_jp")))
        except UnicodeDecodeError:
            pass
# lv_font_conv refuses code points the font lacks (U+2252 in practice).
print(",".join(hex(c) for c in sorted(cps) if c in cmap))
PY
)
npx -y lv_font_conv@1.5.3 --font "$TMP/noto-jp.otf" --size 16 --bpp 4 \
    --format lvgl --lv-font-name muse_font_cjk_jp_16 --no-compress \
    -r 0x3000-0x30FF -r 0xFF00-0xFFEF -r "$JIS" -o "$TMP/font.c"
sed -e 's|#include "lvgl/lvgl.h"|#include "lvgl.h"|' -e "s|$TMP/||g" \
    -e 's|noto-jp.otf|NotoSansJP-Medium.otf|' "$TMP/font.c" > "$OUT"
echo "wrote $OUT"
