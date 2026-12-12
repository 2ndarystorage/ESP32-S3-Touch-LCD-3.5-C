/*
 * epaper_epd154.h - e-Paper I2Cモジュール (Waveshare 1.54" 200x200) ドライバ
 *
 * スイッチサイエンス SKU 3887 / Crescent CRESCENT-009:
 * Waveshare 1.54インチ 200x200 E-Ink パネルを SC18IS602B (I2C->SPIブリッジ)
 * 経由で駆動する。パネル制御シーケンスはメーカー提供サンプル (Arduino版) の
 *   V1: epd1in54.cpp    (LUT を送る旧世代。基板裏に [V2] マークが無いもの)
 *   V2: epd1in54_V2.cpp (OTP 波形の新世代。2020年4月以降出荷分)
 * の移植で、ユーザーの standalone プロジェクト esp32-epaper-i2c で
 * 実機検証されたコードをこの SDK に取り込んだもの。
 *
 * 使い方:
 *   sc18is602_init(sda, scl, addr, freq);   // ブリッジ初期化が先
 *   epaper_epd154_init(panel);              // panel = EPAPER_PANEL_V1 / V2
 *   epaper_fb_clear(EPAPER_WHITE);
 *   ... epaper_fb_* でフレームバッファ (200x200, 5000 バイト) に描く ...
 *   epaper_display_full();                  // 全画面リフレッシュ
 *   epaper_sleep();                         // 表示は保持される
 *   // 次に描くときは epaper_epd154_init(panel) を呼び直す
 *
 * 色は EPAPER_BLACK=0 / EPAPER_WHITE=1 (バッファの bit そのまま: 1=白)。
 */
#pragma once

#include <stdint.h>
#include "esp_err.h"

#define EPAPER_WIDTH   200
#define EPAPER_HEIGHT  200
#define EPAPER_FB_SIZE (EPAPER_WIDTH * EPAPER_HEIGHT / 8)   /* 5000 bytes */

#define EPAPER_BLACK 0
#define EPAPER_WHITE 1

#define EPAPER_PANEL_V1 1
#define EPAPER_PANEL_V2 2

/* パネル初期化。ブリッジ (sc18is602_init) の後に呼ぶ。
 * スリープ復帰・世代切替のときも呼び直してよい。 */
esp_err_t epaper_epd154_init(int panel);

/* ディープスリープさせる (表示は保持される。復帰は epaper_epd154_init) */
void epaper_sleep(void);

/* ---- フレームバッファ描画 (この段階ではまだ実表示は変わらない) ---- */
void epaper_fb_clear(int color);
void epaper_fb_draw_pixel(int x, int y, int color);
void epaper_fb_draw_line(int x0, int y0, int x1, int y1, int color);
void epaper_fb_draw_rect(int x0, int y0, int x1, int y1, int color);         /* 枠 */
void epaper_fb_fill_rect(int x0, int y0, int x1, int y1, int color);         /* 塗り */
void epaper_fb_draw_circle(int x, int y, int radius, int color);
void epaper_fb_fill_circle(int x, int y, int radius, int color);
/* 1bit ビットマップを描く (msb=左端, bit=1 の画素を color で描く) */
void epaper_fb_draw_bitmap(int x, int y, int w, int h, const uint8_t *bits, int color);

/* ---- 実表示への反映 ---- */
/* 全画面リフレッシュ。表示後に部分リフレッシュのベース画像も内部で揃える。 */
esp_err_t epaper_display_full(void);

/* 矩形領域だけ部分リフレッシュ。x と w は 8 の倍数に切り捨てられる。
 * epaper_display_full() の後に使うこと。 */
esp_err_t epaper_display_window(int x, int y, int w, int h);

/* フレームバッファそのもの (直接描きたい場合) */
uint8_t *epaper_framebuffer(void);
