/*
 * Copyright (c) Meta Platforms, Inc. and affiliates.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/* Voice-note translator. See translate.h. */

#include "translate.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "muse_chat.h"
#include "muse_ui.h"
#include "voicevox.h"

static const char *TAG = "translate";

typedef struct {
    const char *sl;      /* endpoint language code */
    const char *tl;
    const char *sl_name;
    const char *tl_name;
    const char *label;   /* panel row */
} direction_t;

static const direction_t DIRECTIONS[] = {
    { "ja", "en", "日本語", "英語", "日本語 → 英語" },
    { "en", "ja", "英語", "日本語", "英語 → 日本語" },
    { "ja", "zh-CN", "日本語", "中国語", "日本語 → 中国語" },
    { "zh-CN", "ja", "中国語", "日本語", "中国語 → 日本語" },
    { "en", "zh-CN", "英語", "中国語", "英語 → 中国語" },
    { "zh-CN", "en", "中国語", "英語", "中国語 → 英語" },
};
#define DIR_COUNT ((int)(sizeof(DIRECTIONS) / sizeof(DIRECTIONS[0])))

#define TR_HEARD_MAX 1024
#define TR_RESP_MAX (16 * 1024)
#define TR_OUT_MAX 3072

typedef struct {
    muse_ui_media_event_t ev;
    int index;
} ui_msg_t;

static QueueHandle_t s_queue;
static volatile bool s_armed;
static int s_dir = -1;
static char s_last_heard[TR_HEARD_MAX];
static char s_candidate[TR_HEARD_MAX];
static int s_candidate_age;   /* polls the candidate has been stable */

/* ---- URL encoding ------------------------------------------------------ */

static int url_encode(char *dst, size_t cap, const char *src)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t w = 0;
    for (const uint8_t *p = (const uint8_t *)src; *p; p++) {
        uint8_t c = *p;
        bool plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                     (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                     c == '.' || c == '~';
        size_t need = plain ? 1 : 3;
        if (w + need + 1 > cap) {
            break;
        }
        if (plain) {
            dst[w++] = (char)c;
        } else {
            dst[w++] = '%';
            dst[w++] = hex[c >> 4];
            dst[w++] = hex[c & 0xF];
        }
    }
    dst[w] = '\0';
    return (int)w;
}

/* ---- response parsing ---------------------------------------------------- */

/* Append the UTF-8 encoding of a code point. Returns bytes written. */
static int utf8_put(char *dst, uint32_t cp)
{
    if (cp < 0x80) {
        dst[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        dst[0] = (char)(0xC0 | (cp >> 6));
        dst[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        dst[0] = (char)(0xE0 | (cp >> 12));
        dst[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        dst[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    dst[0] = (char)(0xF0 | (cp >> 18));
    dst[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    dst[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    dst[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* Parse one JSON string starting at *pp (which points at its opening
 * quote) into dst; *pp advances past the closing quote. Returns the
 * length written, or -1 when malformed. */
static int json_string(const char **pp, char *dst, size_t cap)
{
    const char *p = *pp;
    if (*p != '"') {
        return -1;
    }
    p++;
    size_t w = 0;
    while (*p && *p != '"') {
        uint32_t cp;
        if (*p == '\\') {
            p++;
            switch (*p) {
            case 'n': cp = '\n'; p++; break;
            case 't': cp = '\t'; p++; break;
            case 'r': cp = '\r'; p++; break;
            case 'b': cp = '\b'; p++; break;
            case 'f': cp = '\f'; p++; break;
            case '/': cp = '/'; p++; break;
            case '\\': cp = '\\'; p++; break;
            case '"': cp = '"'; p++; break;
            case 'u': {
                uint32_t v = 0;
                for (int i = 0; i < 4 && p[1 + i]; i++) {
                    char h = p[1 + i];
                    v <<= 4;
                    if (h >= '0' && h <= '9') v |= (uint32_t)(h - '0');
                    else if (h >= 'a' && h <= 'f') v |= (uint32_t)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') v |= (uint32_t)(h - 'A' + 10);
                    else return -1;
                }
                p += 5;
                cp = v;
                break;
            }
            default:
                return -1;
            }
        } else {
            cp = (uint8_t)*p++;
        }
        /* Multi-byte UTF-8 in the source passes through byte-wise
         * only when copied raw; decode properly: bytes >= 0x80 are
         * part of a sequence, copy the whole sequence. */
        if (cp >= 0x80 && cp < 0xF8) {
            /* Raw UTF-8 sequence: copy its remaining bytes as-is. */
            int extra = cp >= 0xF0 ? 3 : cp >= 0xE0 ? 2 : 1;
            if (w + 1 + (size_t)extra + 1 > cap) {
                return -1;
            }
            dst[w++] = (char)cp;
            for (int i = 0; i < extra && *p; i++) {
                dst[w++] = *p++;
            }
            continue;
        }
        char enc[4];
        int n = utf8_put(enc, cp);
        if (w + (size_t)n + 1 > cap) {
            return -1;
        }
        memcpy(dst + w, enc, (size_t)n);
        w += (size_t)n;
    }
    if (*p != '"') {
        return -1;
    }
    *pp = p + 1;
    dst[w] = '\0';
    return (int)w;
}

/* The gtx response is [[["seg","src",...],...],...]: the first
 * string of each depth-3 array is one translated segment. Join them
 * into out. */
static bool parse_gtx(const char *resp, char *out, size_t cap)
{
    size_t w = 0;
    int depth = 0;
    bool expect_seg = false;
    const char *p = resp;
    char seg[1024];
    while (*p) {
        if (*p == '[') {
            depth++;
            if (depth == 3) {
                expect_seg = true;
            }
            p++;
        } else if (*p == ']') {
            depth--;
            p++;
        } else if (*p == '"') {
            if (depth == 3 && expect_seg) {
                int n = json_string(&p, seg, sizeof(seg));
                if (n < 0) {
                    return false;
                }
                if (w + (size_t)n + 1 > cap) {
                    break;
                }
                memcpy(out + w, seg, (size_t)n);
                w += (size_t)n;
                expect_seg = false;
            } else {
                /* Skip the string as a unit. */
                char scratch[16];
                const char *q = p;
                /* Parse into a throwaway with a large-enough path:
                 * reuse json_string with a big scratch is wrong for
                 * long strings; scan manually instead. */
                q++;
                while (*q && *q != '"') {
                    if (*q == '\\') {
                        q++;
                    }
                    if (*q) {
                        q++;
                    }
                }
                if (*q != '"') {
                    return false;
                }
                (void)scratch;
                p = q + 1;
            }
        } else {
            p++;
        }
    }
    out[w] = '\0';
    return w > 0;
}

/* ---- translation fetch --------------------------------------------------- */

static bool translate_fetch(const direction_t *d, const char *text,
                            char *out, size_t cap)
{
    char q[TR_HEARD_MAX * 3 + 8];
    url_encode(q, sizeof(q), text);
    char url[TR_HEARD_MAX * 3 + 160];
    snprintf(url, sizeof(url),
             "https://translate.googleapis.com/translate_a/single"
             "?client=gtx&sl=%s&tl=%s&dt=t&q=%s",
             d->sl, d->tl, q);
    char *resp = heap_caps_malloc(TR_RESP_MAX + 1, MALLOC_CAP_SPIRAM);
    if (!resp) {
        return false;
    }
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 15000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .user_agent = "Mozilla/5.0 (ESP32S3; MuseGadget translate)",
        .buffer_size = 4096,
    };
    esp_http_client_handle_t http = esp_http_client_init(&cfg);
    bool ok = false;
    if (http) {
        if (esp_http_client_open(http, 0) == ESP_OK) {
            esp_http_client_fetch_headers(http);
            int status = esp_http_client_get_status_code(http);
            size_t have = 0;
            int n;
            while (have < TR_RESP_MAX &&
                   (n = esp_http_client_read(http, resp + have,
                                             TR_RESP_MAX - have)) > 0) {
                have += (size_t)n;
            }
            resp[have] = '\0';
            ok = status == 200 && have > 0 && parse_gtx(resp, out, cap);
        }
        esp_http_client_cleanup(http);
    }
    heap_caps_free(resp);
    return ok;
}

/* ---- panel + polling ----------------------------------------------------- */

static void show_directions(void)
{
    const char *items[DIR_COUNT];
    for (int i = 0; i < DIR_COUNT; i++) {
        items[i] = DIRECTIONS[i].label;
    }
    muse_ui_media_show_list(MUSE_UI_MEDIA_TRANSLATE, "翻訳", items, DIR_COUNT);
}

static void show_waiting(void)
{
    char body[256];
    snprintf(body, sizeof(body),
             "翻訳モード：%s\n\n"
             "マイクボタンを押して話してください。\n"
             "話した内容が翻訳されて、ここに表示されます。",
             DIRECTIONS[s_dir].label);
    muse_ui_media_show_text(MUSE_UI_MEDIA_TRANSLATE, "翻訳", body);
}

static void do_translate(const char *heard)
{
    const direction_t *d = &DIRECTIONS[s_dir];
    char translated[TR_OUT_MAX];
    if (!translate_fetch(d, heard, translated, sizeof(translated))) {
        muse_ui_media_show_text(MUSE_UI_MEDIA_TRANSLATE, "翻訳",
                                "翻訳に失敗しました。\n"
                                "Wi-Fi接続を確認して、もう一度話してください。");
        return;
    }
    char body[TR_HEARD_MAX + TR_OUT_MAX + 128];
    snprintf(body, sizeof(body), "原文（%s）\n%s\n\n訳文（%s）\n%s",
             d->sl_name, heard, d->tl_name, translated);
    muse_ui_media_show_text(MUSE_UI_MEDIA_TRANSLATE, "翻訳", body);
    if (strcmp(d->tl, "ja") == 0) {
        voicevox_say(translated, -1);
    }
    ESP_LOGI(TAG, "translated %s -> %s", d->sl, d->tl);
}

static void poll_task(void *arg)
{
    (void)arg;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(500));
        if (!s_armed || s_dir < 0) {
            continue;
        }
        const char *heard = muse_chat_heard_text();
        if (!heard || !heard[0]) {
            continue;
        }
        if (strcmp(heard, s_candidate) != 0) {
            snprintf(s_candidate, sizeof(s_candidate), "%s", heard);
            s_candidate_age = 0;
            continue;
        }
        /* The transcript settles once the turn's row has arrived;
         * translate it after ~1.5 s unchanged, once per transcript. */
        if (++s_candidate_age >= 3 &&
            strcmp(s_candidate, s_last_heard) != 0) {
            snprintf(s_last_heard, sizeof(s_last_heard), "%s", s_candidate);
            do_translate(s_last_heard);
        }
    }
}

static void translate_ui_cb(muse_ui_media_event_t ev, int index)
{
    if (s_queue) {
        ui_msg_t m = { .ev = ev, .index = index };
        xQueueSend(s_queue, &m, 0);
    }
}

static void translate_task(void *arg)
{
    (void)arg;
    ui_msg_t m;
    while (true) {
        if (xQueueReceive(s_queue, &m, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        switch (m.ev) {
        case MUSE_UI_MEDIA_EV_OPEN:
            show_directions();
            break;
        case MUSE_UI_MEDIA_EV_ITEM:
            if (m.index >= 0 && m.index < DIR_COUNT) {
                s_dir = m.index;
                s_last_heard[0] = '\0';
                s_candidate[0] = '\0';
                s_candidate_age = 0;
                s_armed = true;
                show_waiting();
            }
            break;
        case MUSE_UI_MEDIA_EV_STOP:
            /* Nothing plays from here except a Japanese translation
             * already handed to VOICEVOX; disarm instead. */
            s_armed = false;
            show_directions();
            break;
        case MUSE_UI_MEDIA_EV_CLOSE:
        case MUSE_UI_MEDIA_EV_BACK:
            s_armed = false;
            break;
        }
    }
}

void translate_start(void)
{
    static bool started;
    if (started) return;
    started = true;
    s_queue = xQueueCreate(8, sizeof(ui_msg_t));
    if (!s_queue) {
        ESP_LOGE(TAG, "queue create failed");
        return;
    }
    muse_ui_media_set_callback(MUSE_UI_MEDIA_TRANSLATE, translate_ui_cb);
    if (xTaskCreateWithCaps(translate_task, "translate", 8192, NULL, 4, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS ||
        xTaskCreateWithCaps(poll_task, "translate_poll", 8192, NULL, 4, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
    }
}
