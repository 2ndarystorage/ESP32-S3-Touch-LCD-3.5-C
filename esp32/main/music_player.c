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

/* MP3 music player. See music_player.h. */

#include "music_player.h"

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
#include "minimp3.h"
#include "muse_audio.h"
#include "muse_state.h"
#include "muse_ui.h"
#include "photo_rx.h"

static const char *TAG = "music";

#define MUSIC_DIR "/sdcard/media/music"
#define MUSIC_MAX_TRACKS 64
#define MUSIC_NAME_MAX 48
#define MUSIC_IN_BYTES 16384        /* MP3 stream read-ahead */
#define MUSIC_OUT_FRAMES 1600       /* 100 ms of 16 kHz mono per write */

typedef enum { CMD_PLAY, CMD_STOP, CMD_REFRESH } cmd_kind_t;
typedef struct {
    cmd_kind_t kind;
    int index;
} cmd_t;

static QueueHandle_t s_queue;
static volatile bool s_stop_req;
static char s_tracks[MUSIC_MAX_TRACKS][MUSIC_NAME_MAX];
static int s_track_count = -1;      /* -1 = not scanned yet */
static int s_playing = -1;          /* track index or -1 */
static bool s_panel_open;

/* ---------------- track list ---------------- */

static bool has_mp3_suffix(const char *name)
{
    size_t n = strlen(name);
    return n > 4 && strcasecmp(name + n - 4, ".mp3") == 0;
}

static void scan_tracks(void)
{
    s_track_count = 0;
    if (photo_rx_ensure_sd() != 0) {
        return;
    }
    DIR *dir = opendir(MUSIC_DIR);
    if (!dir) {
        return;
    }
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL && s_track_count < MUSIC_MAX_TRACKS) {
        if (!has_mp3_suffix(ent->d_name)) {
            continue;
        }
        /* Insertion sort by name: the card holds few files. */
        int i = s_track_count;
        while (i > 0 && strcasecmp(s_tracks[i - 1], ent->d_name) > 0) {
            memcpy(s_tracks[i], s_tracks[i - 1], MUSIC_NAME_MAX);
            i--;
        }
        snprintf(s_tracks[i], MUSIC_NAME_MAX, "%s", ent->d_name);
        s_track_count++;
    }
    closedir(dir);
    ESP_LOGI(TAG, "%d tracks", s_track_count);
}

static void push_list(void)
{
    if (s_track_count < 0) {
        scan_tracks();
    }
    static char rows[MUSIC_MAX_TRACKS][MUSIC_NAME_MAX + 4];
    const char *items[MUSIC_MAX_TRACKS];
    int n = s_track_count;
    if (n == 0) {
        items[0] = "曲がありません（iPhoneから転送してください）";
        n = 1;
    } else {
        for (int i = 0; i < n; i++) {
            /* GCC cannot prove the name fits (rows are exactly
             * name + prefix long); copy bounded by hand. */
            char *r = rows[i];
            size_t cap = sizeof(rows[i]);
            size_t used = 0;
            if (i == s_playing && used + 2 < cap) {
                memcpy(r, "> ", 2);
                used = 2;
            }
            size_t nl = strlen(s_tracks[i]);
            if (used + nl >= cap) nl = cap - used - 1;
            memcpy(r + used, s_tracks[i], nl);
            r[used + nl] = '\0';
            items[i] = rows[i];
        }
    }
    muse_ui_media_show_list(MUSE_UI_MEDIA_MUSIC, "音楽", items, n);
}

/* ---------------- panel events ---------------- */

typedef struct {
    muse_ui_media_event_t ev;
    int index;
} ui_msg_t;
static QueueHandle_t s_ui_queue;

static void music_ui_cb(muse_ui_media_event_t ev, int index)
{
    if (s_ui_queue) {
        ui_msg_t m = { .ev = ev, .index = index };
        xQueueSend(s_ui_queue, &m, 0);
    }
}

/* ---------------- decode + play ---------------- */

/* Streaming resampler to 16 kHz mono: linear interpolation with the
 * phase carried across frames; in[0] is the previous frame's last
 * sample, so `n` usable samples start at index 1. */
typedef struct {
    double step;      /* source samples per output sample */
    double phase;     /* next read position, in source samples */
    int16_t prev;     /* sample before the current frame */
} resamp_t;

static int resamp_run(resamp_t *r, const int16_t *in, int n,
                      int16_t *out, int out_cap)
{
    int produced = 0;
    while (produced < out_cap) {
        int i0 = (int)r->phase;
        if (i0 >= n) {
            break;
        }
        double frac = r->phase - i0;
        int32_t a = (i0 == 0) ? r->prev : in[i0 - 1];
        int32_t b = in[i0];
        out[produced++] = (int16_t)(a + (int32_t)((b - a) * frac));
        r->phase += r->step;
    }
    if (n > 0) {
        r->prev = in[n - 1];
        r->phase -= n;
        if (r->phase < 0) {
            r->phase = 0;
        }
    }
    return produced;
}

/* Play one track to the end (or until stopped / a talk starts).
 * Runs on the player task. Returns true if it played to the end. */
static bool play_track(int index)
{
    char path[sizeof(MUSIC_DIR) + MUSIC_NAME_MAX + 2];
    snprintf(path, sizeof(path), MUSIC_DIR "/%s", s_tracks[index]);
    FILE *f = fopen(path, "rb");
    if (!f) {
        ESP_LOGW(TAG, "cannot open %s", path);
        return false;
    }
    uint8_t *in = heap_caps_malloc(MUSIC_IN_BYTES, MALLOC_CAP_SPIRAM);
    int16_t *pcm = heap_caps_malloc(sizeof(int16_t) * MINIMP3_MAX_SAMPLES_PER_FRAME,
                                    MALLOC_CAP_SPIRAM);
    int16_t *mono = heap_caps_malloc(sizeof(int16_t) * 1153, MALLOC_CAP_SPIRAM);
    int16_t *out = heap_caps_malloc(sizeof(int16_t) * MUSIC_OUT_FRAMES,
                                    MALLOC_CAP_SPIRAM);
    if (!in || !pcm || !mono || !out) {
        ESP_LOGE(TAG, "no memory for playback");
        heap_caps_free(in);
        heap_caps_free(pcm);
        heap_caps_free(mono);
        heap_caps_free(out);
        fclose(f);
        return false;
    }
    mp3dec_t dec;
    mp3dec_init(&dec);
    resamp_t rs = { .step = 0, .phase = 0, .prev = 0 };
    size_t have = 0;
    bool eof = false, finished = false;
    while (!s_stop_req) {
        muse_mode_t mode = muse_state_mode(NULL);
        if (mode == MUSE_MODE_LISTENING || mode == MUSE_MODE_THINKING ||
            mode == MUSE_MODE_SPEAKING) {
            ESP_LOGI(TAG, "talk started; music stops");
            break;
        }
        if (have < MUSIC_IN_BYTES / 2 && !eof) {
            size_t n = fread(in + have, 1, MUSIC_IN_BYTES - have, f);
            if (n == 0) {
                eof = true;
            } else {
                have += n;
            }
        }
        if (have == 0) {
            finished = eof;
            break;
        }
        mp3dec_frame_info_t info;
        int samples = mp3dec_decode_frame(&dec, in, (int)have, pcm, &info);
        if (info.frame_bytes <= 0) {
            break;   /* not MP3 data */
        }
        memmove(in, in + info.frame_bytes, have - (size_t)info.frame_bytes);
        have -= (size_t)info.frame_bytes;
        if (samples <= 0) {
            continue;   /* header-only frame */
        }
        int channels = info.channels > 0 ? info.channels : 1;
        for (int i = 0; i < samples; i++) {
            if (channels == 2) {
                mono[i + 1] = (int16_t)(((int32_t)pcm[2 * i] + pcm[2 * i + 1]) / 2);
            } else {
                mono[i + 1] = pcm[i];
            }
        }
        if (rs.step == 0) {
            rs.step = (double)info.hz / MUSE_AUDIO_RATE;
            rs.phase = 0;
            rs.prev = mono[1];
        }
        int produced = resamp_run(&rs, mono + 1, samples, out, MUSIC_OUT_FRAMES);
        /* resamp_run indexes in[] from 0 as "current frame start";
         * mono+1 is that start, mono[0] holds the previous sample. */
        for (int off = 0; off < produced && !s_stop_req; off += MUSE_AUDIO_CHUNK) {
            int n = produced - off;
            if (n > MUSE_AUDIO_CHUNK) {
                n = MUSE_AUDIO_CHUNK;
            }
            muse_audio_write(out + off, (size_t)n);
        }
    }
    heap_caps_free(in);
    heap_caps_free(pcm);
    heap_caps_free(mono);
    heap_caps_free(out);
    fclose(f);
    return finished;
}

static void player_task(void *arg)
{
    (void)arg;
    cmd_t cmd;
    while (true) {
        if (xQueueReceive(s_queue, &cmd, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (cmd.kind == CMD_REFRESH) {
            s_track_count = -1;
            if (s_panel_open) {
                push_list();
            }
            continue;
        }
        if (cmd.kind == CMD_STOP) {
            s_stop_req = true;
            continue;
        }
        /* CMD_PLAY: play the track, then keep going through the
         * list until stopped. */
        if (cmd.index < 0 || cmd.index >= s_track_count) {
            continue;
        }
        s_stop_req = false;
        int idx = cmd.index;
        while (!s_stop_req) {
            s_playing = idx;
            if (s_panel_open) {
                push_list();
            }
            bool ended = play_track(idx);
            s_playing = -1;
            if (!ended || s_stop_req) {
                break;
            }
            idx = (idx + 1) % s_track_count;
            if (idx == cmd.index) {
                break;   /* one full pass */
            }
        }
        s_playing = -1;
        if (s_panel_open) {
            push_list();
        }
    }
}

static void ui_task(void *arg)
{
    (void)arg;
    ui_msg_t m;
    while (true) {
        if (xQueueReceive(s_ui_queue, &m, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        switch (m.ev) {
        case MUSE_UI_MEDIA_EV_OPEN:
            s_panel_open = true;
            s_track_count = -1;
            push_list();
            break;
        case MUSE_UI_MEDIA_EV_ITEM:
            if (s_track_count > 0 && m.index >= 0 && m.index < s_track_count) {
                cmd_t c = { .kind = CMD_STOP };
                xQueueSend(s_queue, &c, 0);
                c.kind = CMD_PLAY;
                c.index = m.index;
                xQueueSend(s_queue, &c, 0);
            }
            break;
        case MUSE_UI_MEDIA_EV_STOP: {
            cmd_t c = { .kind = CMD_STOP };
            xQueueSend(s_queue, &c, 0);
            break;
        }
        case MUSE_UI_MEDIA_EV_CLOSE:
        case MUSE_UI_MEDIA_EV_BACK:
            s_panel_open = false;
            break;
        }
    }
}

void music_player_start(void)
{
    static bool started;
    if (started) return;
    started = true;
    s_queue = xQueueCreate(8, sizeof(cmd_t));
    s_ui_queue = xQueueCreate(8, sizeof(ui_msg_t));
    if (!s_queue || !s_ui_queue) {
        ESP_LOGE(TAG, "queue create failed");
        return;
    }
    muse_ui_media_set_callback(MUSE_UI_MEDIA_MUSIC, music_ui_cb);
    if (xTaskCreateWithCaps(player_task, "music_play", 8192, NULL, 5, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS ||
        xTaskCreateWithCaps(ui_task, "music_ui", 4096, NULL, 4, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
    }
}
