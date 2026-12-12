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

/* Text reader. See reader.h. */

#include "reader.h"

#include <dirent.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "muse_ui.h"
#include "photo_rx.h"
#include "speech_feed.h"

static const char *TAG = "reader";

#define TEXTS_DIR "/sdcard/media/texts"
#define READER_MAX_FILES 64
#define READER_NAME_MAX 48
#define READER_MAX_BYTES (256 * 1024)
#define READER_CHUNK_MAX 600        /* bytes per fed sentence group */
#define READER_MAX_CHUNKS 400

typedef struct {
    muse_ui_media_event_t ev;
    int index;
} ui_msg_t;

static QueueHandle_t s_queue;
static char s_files[READER_MAX_FILES][READER_NAME_MAX];
static int s_file_count = -1;
static bool s_panel_open;

static void scan_files(void)
{
    s_file_count = 0;
    if (photo_rx_ensure_sd() != 0) {
        return;
    }
    DIR *dir = opendir(TEXTS_DIR);
    if (!dir) {
        return;
    }
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL && s_file_count < READER_MAX_FILES) {
        const char *name = ent->d_name;
        size_t n = strlen(name);
        if (n <= 4 || strcasecmp(name + n - 4, ".txt") != 0) {
            continue;
        }
        int i = s_file_count;
        while (i > 0 && strcasecmp(s_files[i - 1], name) > 0) {
            memcpy(s_files[i], s_files[i - 1], READER_NAME_MAX);
            i--;
        }
        snprintf(s_files[i], READER_NAME_MAX, "%s", name);
        s_file_count++;
    }
    closedir(dir);
    ESP_LOGI(TAG, "%d texts", s_file_count);
}

static void push_list(void)
{
    if (s_file_count < 0) {
        scan_files();
    }
    const char *items[READER_MAX_FILES];
    int n = s_file_count;
    if (n == 0) {
        items[0] = "文章がありません（iPhoneから転送してください）";
        n = 1;
    } else {
        for (int i = 0; i < n; i++) {
            items[i] = s_files[i];
        }
    }
    muse_ui_media_show_list(MUSE_UI_MEDIA_READER, "読書リーダー", items, n);
}

/* Length of the UTF-8 character starting at p (1 for ASCII and for
 * a stray continuation byte). */
static int utf8_len(const uint8_t *p)
{
    if (*p < 0x80) return 1;
    if ((*p & 0xE0) == 0xC0) return 2;
    if ((*p & 0xF0) == 0xE0) return 3;
    if ((*p & 0xF8) == 0xF0) return 4;
    return 1;
}

/* True when the character ending just before p is a sentence end
 * (。！？ or a newline). p points just past the character. */
static bool sentence_end_before(const uint8_t *text, size_t p)
{
    if (p == 0) {
        return false;
    }
    if (text[p - 1] == '\n') {
        return true;
    }
    if (p >= 3) {
        const uint8_t *c = text + p - 3;
        /* 。 U+3002 = E3 80 82, ！ U+FF01 = EF BC 81, ？ U+FF1F = EF BC 9F */
        if (c[0] == 0xE3 && c[1] == 0x80 && c[2] == 0x82) return true;
        if (c[0] == 0xEF && c[1] == 0xBC && (c[2] == 0x81 || c[2] == 0x9F)) return true;
    }
    return false;
}

/* Read one file and feed it to VOICEVOX in sentence groups. */
static void read_file(int index)
{
    char path[sizeof(TEXTS_DIR) + READER_NAME_MAX + 2];
    snprintf(path, sizeof(path), TEXTS_DIR "/%s", s_files[index]);
    FILE *f = fopen(path, "rb");
    if (!f) {
        ESP_LOGW(TAG, "cannot open %s", path);
        return;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > READER_MAX_BYTES) {
        fclose(f);
        return;
    }
    char *text = heap_caps_malloc((size_t)size + 1, MALLOC_CAP_SPIRAM);
    if (!text || fread(text, 1, (size_t)size, f) != (size_t)size) {
        heap_caps_free(text);
        fclose(f);
        return;
    }
    fclose(f);
    text[size] = '\0';

    /* Skip a UTF-8 BOM. */
    char *start = text;
    if ((uint8_t)start[0] == 0xEF && (uint8_t)start[1] == 0xBB &&
        (uint8_t)start[2] == 0xBF) {
        start += 3;
    }

    /* Split into chunks of at most READER_CHUNK_MAX bytes. A chunk
     * ends at a sentence end once it is at least half full, or at
     * the byte cap (preferring the last sentence end seen); each
     * chunk is copied into its own allocation, and the feeder
     * copies them again, so everything here is freed on return. */
    const char *chunks[READER_MAX_CHUNKS];
    int nchunks = 0;
    uint8_t *base = (uint8_t *)text;
    uint8_t *p = (uint8_t *)start;
    uint8_t *end = base + size;
    while (p < end && nchunks < READER_MAX_CHUNKS) {
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) {
            p++;   /* skip blank space between chunks */
        }
        if (p >= end) {
            break;
        }
        uint8_t *chunk_start = p;
        size_t chunk_len = 0;
        size_t last_break = 0;   /* chunk_len just past a sentence end */
        while (p < end) {
            int cl = utf8_len(p);
            if (chunk_len > 0 && chunk_len + (size_t)cl > READER_CHUNK_MAX) {
                break;
            }
            p += cl;
            chunk_len += (size_t)cl;
            if (sentence_end_before(base, (size_t)(p - base))) {
                last_break = chunk_len;
                if (chunk_len >= READER_CHUNK_MAX / 2) {
                    break;   /* long enough: cut at this sentence end */
                }
            }
        }
        size_t use = chunk_len;
        if (chunk_len >= READER_CHUNK_MAX && last_break > 0) {
            use = last_break;   /* full: prefer the sentence boundary */
            p = chunk_start + use;
        }
        char *copy = heap_caps_malloc(use + 1, MALLOC_CAP_SPIRAM);
        if (!copy) {
            break;
        }
        memcpy(copy, chunk_start, use);
        copy[use] = '\0';
        chunks[nchunks++] = copy;
    }
    if (nchunks > 0) {
        char status[128];
        snprintf(status, sizeof(status),
                 "「%s」を読み上げます（%d文）。\n"
                 "止めるときは上の■ボタンを押してください。",
                 s_files[index], nchunks);
        muse_ui_media_show_text(MUSE_UI_MEDIA_READER, "読書リーダー", status);
        speech_feed_play(chunks, nchunks, NULL, NULL);
        ESP_LOGI(TAG, "reading %s in %d chunks", s_files[index], nchunks);
    }
    for (int i = 0; i < nchunks; i++) {
        heap_caps_free((void *)chunks[i]);
    }
    heap_caps_free(text);
}

static void reader_ui_cb(muse_ui_media_event_t ev, int index)
{
    if (s_queue) {
        ui_msg_t m = { .ev = ev, .index = index };
        xQueueSend(s_queue, &m, 0);
    }
}

static void reader_task(void *arg)
{
    (void)arg;
    ui_msg_t m;
    while (true) {
        if (xQueueReceive(s_queue, &m, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        switch (m.ev) {
        case MUSE_UI_MEDIA_EV_OPEN:
            s_panel_open = true;
            s_file_count = -1;
            push_list();
            break;
        case MUSE_UI_MEDIA_EV_ITEM:
            if (s_file_count > 0 && m.index >= 0 && m.index < s_file_count) {
                read_file(m.index);
            }
            break;
        case MUSE_UI_MEDIA_EV_STOP:
            speech_feed_stop();
            if (s_panel_open) {
                push_list();
            }
            break;
        case MUSE_UI_MEDIA_EV_CLOSE:
        case MUSE_UI_MEDIA_EV_BACK:
            s_panel_open = false;
            break;
        }
    }
}

void reader_start(void)
{
    static bool started;
    if (started) return;
    started = true;
    s_queue = xQueueCreate(8, sizeof(ui_msg_t));
    if (!s_queue) {
        ESP_LOGE(TAG, "queue create failed");
        return;
    }
    muse_ui_media_set_callback(MUSE_UI_MEDIA_READER, reader_ui_cb);
    if (xTaskCreateWithCaps(reader_task, "reader", 8192, NULL, 4, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
    }
}
