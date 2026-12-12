/*
 * epaper_chat.c - e-Paper I2Cモジュールへのチャット表示
 *
 * 構成:
 *   epaper_chat_post() はメッセージをリングバッファ (最大 8 件) に積み、
 *   描画タスクへ通知するだけ。描画タスクが最新 8 件を下詰めでレイアウトし、
 *   全画面リフレッシュする (E-Ink なので部分更新は使わない)。
 *   表示後はパネルをディープスリープさせ、次の更新時に初期化し直す。
 *
 * レイアウト (200x200):
 *   y=0..17   ヘッダー (黒帯に "Muse Chat" + 状態)
 *   y=22..    メッセージ列。各メッセージは話者チップ (YOU / Muse) の行と
 *             本文行 (16px グリフ、行ピッチ 19px)。画面に入る分だけ表示し、
 *             古いものは上へスクロールアウトする。
 *   本文の折り返しはピクセル幅ベース (ASCII 8px / その他 16px)。
 *   行頭禁則 (。 、 ！ ？ など) は muse_text_cjk() に従う。
 */

#include "epaper_chat.h"

#include <string.h>
#include <stdlib.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "epaper_epd154.h"
#include "epaper_font16.h"
#include "epaper_sc18is602.h"
#include "muse_text.h"   /* components/muse: 禁則判定 muse_text_cjk() */

static const char *TAG = "epaper_chat";

#define EPAPER_SDA_GPIO   CONFIG_HOMEHUB_EPAPER_I2C_SDA_GPIO
#define EPAPER_SCL_GPIO   CONFIG_HOMEHUB_EPAPER_I2C_SCL_GPIO
#define EPAPER_I2C_ADDR   CONFIG_HOMEHUB_EPAPER_I2C_ADDR
#define EPAPER_I2C_FREQ   CONFIG_HOMEHUB_EPAPER_I2C_FREQ_HZ
#ifdef CONFIG_HOMEHUB_EPAPER_I2C_PANEL_V2
#define EPAPER_PANEL      EPAPER_PANEL_V2
#else
#define EPAPER_PANEL      EPAPER_PANEL_V1
#endif

#define MSG_MAX        8
#define MSG_TEXT_MAX   1024
#define TEXT_X         6
#define TEXT_W         (EPAPER_WIDTH - 2 * TEXT_X)   /* 188px */
#define HEADER_H       18
#define CONTENT_Y      22
#define LINE_PITCH     19
#define CHIP_H         15
#define MSG_GAP        7

typedef struct {
    bool from_user;
    char text[MSG_TEXT_MAX];
} chat_msg_t;

static chat_msg_t s_msgs[MSG_MAX];
static int s_msg_count;                 /* 有効な件数 (古い順に [0..count) ) */
static chat_msg_t s_snap[MSG_MAX];      /* 描画タスク専用のスナップショット */
static int s_snap_count;
static char s_snap_status[16];
static SemaphoreHandle_t s_lock;
static TaskHandle_t s_task;
static volatile bool s_ready;           /* ブリッジ+パネルの初期化が済んだ */
static volatile bool s_panel_asleep;
static char s_status[16];

/* ---------------- UTF-8 ---------------- */

/* s の先頭 1 文字をデコードする。戻り値は消費バイト数 (不正時は 1)。 */
static int utf8_decode(const char *s, uint32_t *cp)
{
    const uint8_t *u = (const uint8_t *)s;
    if (u[0] < 0x80) { *cp = u[0]; return 1; }
    if ((u[0] & 0xE0) == 0xC0 && (u[1] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(u[0] & 0x1F) << 6) | (u[1] & 0x3F); return 2;
    }
    if ((u[0] & 0xF0) == 0xE0 && (u[1] & 0xC0) == 0x80 && (u[2] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(u[0] & 0x0F) << 12) | ((uint32_t)(u[1] & 0x3F) << 6) | (u[2] & 0x3F);
        return 3;
    }
    if ((u[0] & 0xF8) == 0xF0 && (u[1] & 0xC0) == 0x80 && (u[2] & 0xC0) == 0x80 && (u[3] & 0xC0) == 0x80) {
        *cp = ((uint32_t)(u[0] & 0x07) << 18) | ((uint32_t)(u[1] & 0x3F) << 12) |
              ((uint32_t)(u[2] & 0x3F) << 6) | (u[3] & 0x3F);
        return 4;
    }
    *cp = 0xFFFD;
    return 1;
}

/* ---------------- 描画部品 ---------------- */

/* グリフを 1 つ描く。color は EPAPER_BLACK / EPAPER_WHITE。
 * フォントに無い文字は中空の四角 (豆腐) を描く。 */
static void draw_glyph(int x, int y, uint32_t cp, int color)
{
    const uint8_t *g = epaper_font16_glyph(cp);
    if (!g) {
        epaper_fb_draw_rect(x + 1, y + 1, x + 13, y + 13, color);
        return;
    }
    for (int row = 0; row < 16; row++) {
        uint16_t bits = ((uint16_t)g[row * 2] << 8) | g[row * 2 + 1];
        for (int col = 0; col < 16; col++) {
            if (bits & (0x8000 >> col)) epaper_fb_draw_pixel(x + col, y + row, color);
        }
    }
}

/* ASCII 文字列を描く (チップとヘッダー用)。 */
static void draw_ascii(int x, int y, const char *s, int color)
{
    for (; *s; s++) {
        draw_glyph(x, y, (uint8_t)*s, color);
        x += 8;
    }
}

/* 1 行分のテキスト (バイト範囲) を描く。 */
static void draw_text_line(int x, int y, const char *text, int len)
{
    int cx = x;
    int i = 0;
    while (i < len) {
        uint32_t cp;
        int n = utf8_decode(text + i, &cp);
        if (cp == '\t') cp = ' ';
        draw_glyph(cx, y, cp, EPAPER_BLACK);
        cx += epaper_font16_advance(cp);
        i += n;
    }
}

/* テキストを TEXT_W に折り返したときの行数を数え、各行の開始位置と
 * バイト長を lines[] に記録する。戻り値は行数 (max_lines で打ち切り)。 */
typedef struct { int off; int len; } line_span_t;

static int wrap_text(const char *text, line_span_t *lines, int max_lines)
{
    int nlines = 0;
    int i = 0, line_start = 0, line_w = 0, line_len = 0;
    while (text[i] && nlines < max_lines) {
        uint32_t cp;
        int n = utf8_decode(text + i, &cp);
        if (cp == '\n') {
            lines[nlines++] = (line_span_t){ line_start, line_len };
            i += n;
            line_start = i; line_w = 0; line_len = 0;
            continue;
        }
        int adv = epaper_font16_advance(cp == '\t' ? ' ' : cp);
        if (line_w + adv > TEXT_W) {
            /* 行頭禁則: 閉じ punctuation は前の行にぶら下げる */
            if (muse_text_cjk(text + i) == MUSE_TEXT_CJK_CLOSE) {
                line_len += n;
                i += n;
                lines[nlines++] = (line_span_t){ line_start, line_len };
                line_start = i; line_w = 0; line_len = 0;
                continue;
            }
            lines[nlines++] = (line_span_t){ line_start, line_len };
            line_start = i; line_w = 0; line_len = 0;
            if (cp == ' ') { i += n; line_start = i; continue; }  /* 行頭の空白は捨てる */
        }
        line_w += adv;
        line_len += n;
        i += n;
    }
    if (line_len > 0 && nlines < max_lines) {
        lines[nlines++] = (line_span_t){ line_start, line_len };
    }
    return nlines;
}

/* ---------------- レンダリング ---------------- */

#define MAX_LINES_PER_MSG 24

/* 全メッセージを描く。収まらない古いメッセージは途中から表示する。 */
static void render(void)
{
    epaper_fb_clear(EPAPER_WHITE);

    /* ヘッダー */
    epaper_fb_fill_rect(0, 0, EPAPER_WIDTH - 1, HEADER_H - 1, EPAPER_BLACK);
    draw_ascii(6, 1, "Muse Chat", EPAPER_WHITE);
    if (s_snap_status[0]) {
        int w = (int)strlen(s_snap_status) * 8;
        draw_ascii(EPAPER_WIDTH - 6 - w, 1, s_snap_status, EPAPER_WHITE);
    }

    /* 各メッセージの行数を先に数える */
    static line_span_t spans[MSG_MAX][MAX_LINES_PER_MSG];
    int lines_of[MSG_MAX];
    int cost_of[MSG_MAX];   /* チップ行 + 本文行のピクセル高さ */
    for (int m = 0; m < s_snap_count; m++) {
        lines_of[m] = wrap_text(s_snap[m].text, spans[m], MAX_LINES_PER_MSG);
        cost_of[m] = CHIP_H + 2 + lines_of[m] * LINE_PITCH + MSG_GAP;
    }

    /* 下詰め: 入るだけ新しい側から残す */
    int avail = EPAPER_HEIGHT - CONTENT_Y;
    int first = s_snap_count - 1;
    int used = 0;
    while (first >= 0 && used + cost_of[first] <= avail) {
        used += cost_of[first];
        first--;
    }
    first++;

    int y = CONTENT_Y + (avail - used);   /* 下詰めにする */
    for (int m = first; m < s_snap_count; m++) {
        /* 話者チップ */
        if (s_snap[m].from_user) {
            epaper_fb_fill_rect(TEXT_X, y, TEXT_X + 33, y + CHIP_H - 1, EPAPER_BLACK);
            draw_ascii(TEXT_X + 5, y, "YOU", EPAPER_WHITE);
        } else {
            epaper_fb_draw_rect(TEXT_X, y, TEXT_X + 53, y + CHIP_H - 1, EPAPER_BLACK);
            draw_ascii(TEXT_X + 5, y, "Muse", EPAPER_BLACK);
        }
        y += CHIP_H + 2;
        for (int l = 0; l < lines_of[m]; l++) {
            draw_text_line(TEXT_X, y, s_snap[m].text + spans[m][l].off, spans[m][l].len);
            y += LINE_PITCH;
        }
        y += MSG_GAP;
    }
}

static void show_now(void)
{
    if (!s_ready) return;
    if (s_panel_asleep) {
        if (epaper_epd154_init(EPAPER_PANEL) != ESP_OK) {
            ESP_LOGW(TAG, "panel re-init failed");
            return;
        }
        s_panel_asleep = false;
    }
    xSemaphoreTake(s_lock, portMAX_DELAY);
    memcpy(s_snap, s_msgs, sizeof(s_msgs));
    s_snap_count = s_msg_count;
    memcpy(s_snap_status, s_status, sizeof(s_status));
    xSemaphoreGive(s_lock);
    render();
    if (epaper_display_full() == ESP_OK) {
        epaper_sleep();
        s_panel_asleep = true;
    } else {
        ESP_LOGW(TAG, "display refresh failed");
    }
}

static void epaper_chat_task(void *arg)
{
    (void)arg;
    esp_err_t err = sc18is602_init(EPAPER_SDA_GPIO, EPAPER_SCL_GPIO,
                                   (uint8_t)EPAPER_I2C_ADDR, EPAPER_I2C_FREQ);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SC18IS602B not responding at 0x%02X (SDA=%d SCL=%d): %s; e-paper chat disabled",
                 EPAPER_I2C_ADDR, EPAPER_SDA_GPIO, EPAPER_SCL_GPIO, esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }
    if (epaper_epd154_init(EPAPER_PANEL) != ESP_OK) {
        ESP_LOGE(TAG, "panel init failed; e-paper chat disabled");
        vTaskDelete(NULL);
        return;
    }
    s_ready = true;
    ESP_LOGI(TAG, "e-paper chat ready (addr=0x%02X SDA=%d SCL=%d panel=V%d)",
             EPAPER_I2C_ADDR, EPAPER_SDA_GPIO, EPAPER_SCL_GPIO,
             EPAPER_PANEL == EPAPER_PANEL_V2 ? 2 : 1);
    show_now();   /* 起動画面 (ヘッダーのみ) */

    for (;;) {
        /* 更新が来るまで眠る。表示中に来た更新は終わってから続けて処理する */
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        vTaskDelay(pdMS_TO_TICKS(50));   /* 連続 post の合流 */
        while (ulTaskNotifyTake(pdTRUE, 0) > 0) { }
        show_now();
    }
}

/* ---------------- 公開 API ---------------- */

void epaper_chat_start(void)
{
    if (s_task) return;
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return;
    xTaskCreate(epaper_chat_task, "epaper_chat", 6144, NULL, 4, &s_task);
}

void epaper_chat_post(bool from_user, const char *text)
{
    if (!text || !s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (s_msg_count == MSG_MAX) {
        memmove(&s_msgs[0], &s_msgs[1], sizeof(chat_msg_t) * (MSG_MAX - 1));
        s_msg_count = MSG_MAX - 1;
    }
    chat_msg_t *msg = &s_msgs[s_msg_count++];
    msg->from_user = from_user;
    /* UTF-8 の途中で切らない */
    size_t len = strlen(text);
    if (len >= MSG_TEXT_MAX) {
        len = MSG_TEXT_MAX - 4;
        while (len > 0 && (text[len] & 0xC0) == 0x80) len--;
        memcpy(msg->text, text, len);
        memcpy(msg->text + len, "...", 4);   /* 終端 NUL 込み */
    } else {
        memcpy(msg->text, text, len + 1);
    }
    int count = s_msg_count;
    unsigned bytes = (unsigned)strlen(msg->text);
    xSemaphoreGive(s_lock);
    ESP_LOGI(TAG, "post: %s, %u bytes (log has %d)", from_user ? "user" : "Muse",
             bytes, count);
    if (s_task) xTaskNotifyGive(s_task);
}

void epaper_chat_set_status(const char *status_ascii)
{
    if (!s_lock) return;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (status_ascii) {
        strncpy(s_status, status_ascii, sizeof(s_status) - 1);
        s_status[sizeof(s_status) - 1] = '\0';
    } else {
        s_status[0] = '\0';
    }
    xSemaphoreGive(s_lock);
    if (s_task) xTaskNotifyGive(s_task);
}
