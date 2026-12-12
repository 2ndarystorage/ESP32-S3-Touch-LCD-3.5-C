/*
 * epaper_font16.h - e-Paper チャット表示用 16x16 ビットマップフォント参照
 *
 * GNU Unifont 16.0.04 のサブセット (tools/gen_epaper_unifont16.py で生成した
 * epaper_font16_data.h)。収録: ASCII / 一般句読点 / CJK 記号・かな /
 * 全角形・半角カタカナ (連続ブロック) と、常用漢字 2,136 字 + 人名用漢字
 * 864 字 (スパース表、二分探索)。SDK 同梱の muse_font_cjk_16 (LVGL 形式)
 * と同じフォント・バージョンだが、こちらは LVGL に依存しない素の表引き。
 *
 * グリフは 16 行 x 2 バイト = 32 バイト、MSB が左端、1=黒で描くピクセル。
 * ASCII (0x20-0x7E) は Unifont では 8px 幅で、セル左寄せで格納してある
 * (進み幅は epaper_font16_advance() が 8 を返す)。
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

#include "epaper_font16_data.h"

/* コードポイントのグリフ (32 バイト) を返す。収録外は NULL。 */
static inline const uint8_t *epaper_font16_glyph(uint32_t cp)
{
    for (int i = 0; i < EPAPER_FONT16_RANGE_COUNT; i++) {
        if (cp >= epaper_font16_ranges[i].first && cp <= epaper_font16_ranges[i].last) {
            uint32_t idx = epaper_font16_ranges[i].offset + (cp - epaper_font16_ranges[i].first);
            return &epaper_font16_bitmap[idx * 32];
        }
    }
    if (cp <= 0xFFFF) {
        int lo = 0, hi = EPAPER_FONT16_CJK_COUNT - 1;
        while (lo <= hi) {
            int mid = (lo + hi) / 2;
            uint16_t p = epaper_font16_cjk_points[mid];
            if (p == cp) {
                return &epaper_font16_cjk_bitmap[mid * 32];
            }
            if (p < cp) {
                lo = mid + 1;
            } else {
                hi = mid - 1;
            }
        }
    }
    return NULL;
}

/* 描画の進み幅 (px)。ASCII は 8、それ以外は 16。 */
static inline int epaper_font16_advance(uint32_t cp)
{
    return (cp >= 0x20 && cp <= 0x7E) ? 8 : 16;
}

#define EPAPER_FONT16_CELL 16
