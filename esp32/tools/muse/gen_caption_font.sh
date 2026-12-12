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

# Regenerates components/muse/fonts/muse_font_caption_14.c: Montserrat
# Medium at 14 px, 4 bpp, as the anti-aliased caption base font (ASCII,
# Latin-1/Extended, Vietnamese and common punctuation/symbols) selected
# by CONFIG_MUSE_CAPTION_FONT_SMOOTH in place of unscii-16's bitmaps.
# Needs npx; takes Montserrat-Medium.ttf from the LVGL tree when it is
# checked out under managed_components, else downloads it.
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="$HERE/components/muse/fonts/muse_font_caption_14.c"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

TTF="$HERE/managed_components/lvgl__lvgl/scripts/built_in_font/Montserrat-Medium.ttf"
if [ ! -f "$TTF" ]; then
    curl -fsSL -o "$TMP/Montserrat-Medium.ttf" \
        "https://github.com/JulietaUla/Montserrat/raw/master/fonts/ttf/Montserrat-Medium.ttf"
    TTF="$TMP/Montserrat-Medium.ttf"
fi

npx -y lv_font_conv@1.5.3 --font "$TTF" --size 14 --bpp 4 --format lvgl \
    --lv-font-name muse_font_caption_14 --no-compress \
    -r 0x20-0x7E -r 0xA0-0x17F -r 0x1A0-0x1B0 -r 0x1EA0-0x1EF9 \
    -r 0x2010-0x2026 -r 0x202F-0x203A -r 0x20AC -r 0x2122 -r 0x2190-0x2199 \
    -o "$OUT.raw"
sed -e 's|#include "lvgl/lvgl.h"|#include "lvgl.h"|' -e "s|$TMP/||g" \
    -e "s|--font [^ ]*|--font Montserrat-Medium.ttf|" "$OUT.raw" > "$OUT"
rm -f "$OUT.raw"
echo "wrote $OUT"
