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

/*
 * VOICEVOX read-aloud client (voicevox.h). The worker task owns all of
 * it: one queued text at a time, split into sentences, each sentence
 * synthesised by the LAN VOICEVOX ENGINE and played through muse_audio.
 * Every failure (no engine configured, unreachable, timeout, bad WAV)
 * is logged and the item dropped: read-aloud must never stall the link
 * or the conversation paths.
 */

#include "voicevox.h"
#include "voicevox_policy.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "config_store.h"
#include "muse_audio.h"
#include "muse_state.h"

static const char *TAG = "voicevox";

#define VV_URL_KEY "vv_url"
#define VV_SPEAKER_KEY "vv_speaker"
#define VV_URL_MAX 160
#define VV_QUEUE_LEN 4
#define VV_CHUNK_MAX 450          /* bytes of UTF-8 per synthesis call */
#define VV_QUERY_JSON_MAX (256 * 1024)
#define VV_WAV_MAX (4 * 1024 * 1024)
#define VV_HTTP_TIMEOUT_MS 10000
#define VV_IDLE_WAIT_MAX_MS (10 * 60 * 1000)

typedef struct {
    char *text;                   /* PSRAM, owned by the queue slot */
    int speaker;                  /* resolved style id */
} vv_item_t;

static QueueHandle_t s_queue;

/* ------------------------------------------------------------------ */
/* Settings (NVS strings, via config_store)                            */

static bool vv_base_url(char *out, size_t size) {
    if (!config_get_str(VV_URL_KEY, out, size) || !out[0]) {
        /* Fall back to the URL baked into the build, so a wiped NVS
         * does not need the serial console dance again. */
        if (!CONFIG_HOMEHUB_VOICEVOX_DEFAULT_URL[0]) return false;
        snprintf(out, size, "%s", CONFIG_HOMEHUB_VOICEVOX_DEFAULT_URL);
    }
    size_t n = strlen(out);
    while (n && out[n - 1] == '/') out[--n] = '\0';   /* tolerate a slash */
    return n > 0;
}

static int vv_default_speaker(void) {
    char buf[16];
    if (config_get_str(VV_SPEAKER_KEY, buf, sizeof(buf)) && buf[0]) {
        int value;
        if (voicevox_speaker_parse(buf, &value)) return value;
    }
    return CONFIG_HOMEHUB_VOICEVOX_DEFAULT_SPEAKER;
}

/* ------------------------------------------------------------------ */
/* Conversation gate: never talk over Muse.                          */

static bool conversation_active(void) {
    muse_mode_t mode = muse_state_mode(NULL);
    return mode == MUSE_MODE_LISTENING || mode == MUSE_MODE_THINKING
        || mode == MUSE_MODE_SPEAKING;
}

/* True when the conversation is (still) quiet; waits for it to end. */
static bool wait_until_idle(void) {
    int waited = 0;
    while (conversation_active()) {
        if (waited >= VV_IDLE_WAIT_MAX_MS) return false;
        vTaskDelay(pdMS_TO_TICKS(250));
        waited += 250;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Percent-encoding for the audio_query text parameter. UTF-8 bytes   */
/* are encoded per byte; only RFC 3986 unreserved characters pass.     */

static char *url_encode(const char *s) {
    static const char hex[] = "0123456789ABCDEF";
    size_t len = strlen(s);
    char *out = heap_caps_malloc(len * 3 + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) return NULL;
    char *w = out;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
            || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'
            || c == '~') {
            *w++ = (char)c;
        } else {
            *w++ = '%';
            *w++ = hex[c >> 4];
            *w++ = hex[c & 0xF];
        }
    }
    *w = '\0';
    return out;
}

/* ------------------------------------------------------------------ */
/* One HTTP POST, response accumulated into a PSRAM buffer.            */

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
    size_t max;
    bool overflow;
} resp_t;

static esp_err_t vv_http_event(esp_http_client_event_t *evt) {
    resp_t *r = evt->user_data;
    if (evt->event_id != HTTP_EVENT_ON_DATA || !evt->data_len) return ESP_OK;
    if (r->len + (size_t)evt->data_len > r->max) {
        r->overflow = true;
        return ESP_FAIL;
    }
    if (r->len + (size_t)evt->data_len > r->cap) {
        size_t cap = r->cap ? r->cap : 4096;
        while (cap < r->len + (size_t)evt->data_len) cap *= 2;
        uint8_t *next = heap_caps_realloc(r->data, cap,
                                          MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!next) {
            r->overflow = true;
            return ESP_FAIL;
        }
        r->data = next;
        r->cap = cap;
    }
    memcpy(r->data + r->len, evt->data, (size_t)evt->data_len);
    r->len += (size_t)evt->data_len;
    return ESP_OK;
}

/* POST `url` with an optional body; on success returns the response in
 * a PSRAM buffer (caller frees) and its length. NULL on any failure. */
static uint8_t *vv_post(const char *url, const char *content_type,
                        const void *body, size_t body_len,
                        size_t max_resp, size_t *out_len) {
    resp_t resp = { .max = max_resp };
    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_POST,
        .timeout_ms = VV_HTTP_TIMEOUT_MS,
        .event_handler = vv_http_event,
        .user_data = &resp,
        .buffer_size = 2048,
        .buffer_size_tx = 2048,
    };
    esp_http_client_handle_t http = esp_http_client_init(&cfg);
    if (!http) return NULL;
    if (content_type) {
        esp_http_client_set_header(http, "Content-Type", content_type);
    }
    if (body) {
        esp_http_client_set_post_field(http, body, (int)body_len);
    }
    esp_err_t err = esp_http_client_perform(http);
    int status = esp_http_client_get_status_code(http);
    esp_http_client_cleanup(http);
    if (err != ESP_OK || resp.overflow || status != 200) {
        ESP_LOGW(TAG, "POST %s failed: err=%s status=%d%s",
                 url, esp_err_to_name(err), status,
                 resp.overflow ? " (response too large)" : "");
        free(resp.data);
        return NULL;
    }
    *out_len = resp.len;
    return resp.data;
}

/* ------------------------------------------------------------------ */
/* WAV parsing and playback. VOICEVOX answers 24 kHz mono 16-bit PCM  */
/* in a RIFF/WAV container; parse the chunks instead of assuming the  */
/* canonical 44-byte header, and accept any PCM rate / channel count. */

typedef struct {
    const uint8_t *pcm;
    size_t pcm_bytes;
    uint32_t rate;
    uint16_t channels;
} wav_t;

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}
static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static bool wav_parse(const uint8_t *buf, size_t len, wav_t *out) {
    if (len < 44 || memcmp(buf, "RIFF", 4) != 0 || memcmp(buf + 8, "WAVE", 4) != 0) {
        return false;
    }
    uint16_t format = 0, channels = 0, bits = 0;
    uint32_t rate = 0;
    size_t off = 12;
    while (off + 8 <= len) {
        uint32_t size = rd32(buf + off + 4);
        const uint8_t *chunk = buf + off + 8;
        if (size > len - (off + 8)) size = (uint32_t)(len - (off + 8));
        if (memcmp(buf + off, "fmt ", 4) == 0 && size >= 16) {
            format = rd16(chunk);
            channels = rd16(chunk + 2);
            rate = rd32(chunk + 4);
            bits = rd16(chunk + 14);
        } else if (memcmp(buf + off, "data", 4) == 0) {
            if (format != 1 || bits != 16 || !channels || !rate) return false;
            out->pcm = chunk;
            out->pcm_bytes = size & ~(size_t)1;
            out->rate = rate;
            out->channels = channels;
            return true;
        }
        off += 8 + size + (size & 1);
    }
    return false;
}

/* Resample to muse_audio's 16 kHz mono (linear interpolation, stereo
 * downmixed first) and write it out a chunk at a time, yielding the
 * speaker as soon as a conversation starts. */
static bool wav_play(const wav_t *w) {
    const int16_t *src = (const int16_t *)w->pcm;
    size_t src_frames = w->pcm_bytes / (sizeof(int16_t) * w->channels);
    size_t out_frames = (size_t)((uint64_t)src_frames * MUSE_AUDIO_RATE / w->rate);
    if (!out_frames) return false;
    int16_t *out = heap_caps_malloc(out_frames * sizeof(int16_t),
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out) {
        ESP_LOGW(TAG, "no memory to resample %u frames", (unsigned)src_frames);
        return false;
    }
    for (size_t i = 0; i < out_frames; i++) {
        /* Source position in 16.16 fixed point. */
        uint64_t pos = (uint64_t)i * w->rate;
        size_t idx = (size_t)(pos / MUSE_AUDIO_RATE);
        uint32_t frac = (uint32_t)((pos % MUSE_AUDIO_RATE) * 65536 / MUSE_AUDIO_RATE);
        if (idx >= src_frames) idx = src_frames - 1;
        size_t next = idx + 1 < src_frames ? idx + 1 : idx;
        int32_t a = 0, b = 0;
        for (uint16_t ch = 0; ch < w->channels; ch++) {
            a += src[idx * w->channels + ch];
            b += src[next * w->channels + ch];
        }
        a /= (int32_t)w->channels;
        b /= (int32_t)w->channels;
        out[i] = (int16_t)(a + (int32_t)((b - a) * (int32_t)frac / 65536));
    }
    size_t off = 0;
    for (; off < out_frames;) {
        if (conversation_active()) {
            ESP_LOGI(TAG, "playback interrupted by a conversation");
            break;
        }
        size_t n = out_frames - off > MUSE_AUDIO_CHUNK
                 ? MUSE_AUDIO_CHUNK : out_frames - off;
        if (muse_audio_write(out + off, n) != ESP_OK) {
            ESP_LOGW(TAG, "speaker write failed; dropping the rest");
            break;
        }
        off += n;
    }
    free(out);
    ESP_LOGI(TAG, "played %u/%u PCM frames at %d Hz", (unsigned)off,
             (unsigned)out_frames, MUSE_AUDIO_RATE);
    return off == out_frames;
}

/* ------------------------------------------------------------------ */
/* Sentence splitting. Delimiters are the 3-byte UTF-8 forms of       */
/* U+3002, U+FF01 and U+FF1F (kept with their sentence) and '\n'       */
/* (dropped). A run longer than VV_CHUNK_MAX is cut at its last       */
/* U+3001, else at a UTF-8 boundary. Byte-level matching is safe:     */
/* UTF-8 is self-synchronising, so these sequences cannot appear      */
/* inside another character.                                          */

static bool at_delimiter(const char *p, size_t remain) {
    if (remain < 3) return false;
    return memcmp(p, "。", 3) == 0 || memcmp(p, "！", 3) == 0
        || memcmp(p, "？", 3) == 0;
}

/* Length of the next chunk starting at text[pos]; 0 when only
 * whitespace remains. */
static size_t next_chunk_len(const char *text, size_t len, size_t pos) {
    while (pos < len && (text[pos] == ' ' || text[pos] == '\n'
                         || text[pos] == '\r' || text[pos] == '\t')) {
        pos++;
    }
    if (pos >= len) return 0;
    size_t start = pos;
    size_t last_comma_end = 0;
    while (pos < len) {
        if (text[pos] == '\n') break;
        if (at_delimiter(text + pos, len - pos)) {
            pos += 3;
            break;
        }
        if (memcmp(text + pos, "、", 3) == 0) last_comma_end = pos + 3;
        if (pos - start >= VV_CHUNK_MAX) break;
        pos += (text[pos] & 0x80) ? ((text[pos] & 0xE0) == 0xC0 ? 2
                 : (text[pos] & 0xF0) == 0xE0 ? 3 : 4) : 1;
    }
    if (pos - start > VV_CHUNK_MAX && last_comma_end > start) {
        return last_comma_end - start;
    }
    return pos - start;
}

/* ------------------------------------------------------------------ */
/* One sentence: audio_query, then synthesis with the returned JSON.   */

static bool speak_chunk(const char *base, const char *chunk, int speaker) {
    char *enc = url_encode(chunk);
    if (!enc) return false;
    size_t url_len = strlen(base) + strlen(enc) + 64;
    char *url = heap_caps_malloc(url_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!url) {
        free(enc);
        return false;
    }
    snprintf(url, url_len, "%s/audio_query?text=%s&speaker=%d", base, enc, speaker);
    free(enc);
    size_t query_len = 0;
    uint8_t *query = vv_post(url, NULL, NULL, 0, VV_QUERY_JSON_MAX, &query_len);
    if (!query) {
        free(url);
        return false;
    }
    snprintf(url, url_len, "%s/synthesis?speaker=%d", base, speaker);
    size_t wav_len = 0;
    uint8_t *wav = vv_post(url, "application/json", query, query_len,
                           VV_WAV_MAX, &wav_len);
    free(url);
    free(query);
    if (!wav) return false;
    wav_t parsed;
    bool played = false;
    if (wav_parse(wav, wav_len, &parsed)) {
        played = wav_play(&parsed);
    } else {
        ESP_LOGW(TAG, "synthesis response is not PCM WAV (%u bytes)",
                 (unsigned)wav_len);
    }
    free(wav);
    return played;
}

static void vv_task(void *arg) {
    (void)arg;
    char base[VV_URL_MAX + 1];
    for (;;) {
        vv_item_t item;
        if (xQueueReceive(s_queue, &item, portMAX_DELAY) != pdTRUE) continue;
        if (!wait_until_idle()) {
            ESP_LOGW(TAG, "conversation still active; dropping read-aloud");
            free(item.text);
            continue;
        }
        if (!vv_base_url(base, sizeof(base))) {
            ESP_LOGW(TAG, "no VOICEVOX engine URL configured; dropping");
            free(item.text);
            continue;
        }
        size_t len = strlen(item.text);
        size_t pos = 0, chunk_len;
        int chunks = 0;
        while ((chunk_len = next_chunk_len(item.text, len, pos)) > 0) {
            /* next_chunk_len skips leading blanks itself; find its start. */
            size_t start = pos;
            while (start < len && (item.text[start] == ' ' || item.text[start] == '\n'
                                   || item.text[start] == '\r' || item.text[start] == '\t')) {
                start++;
            }
            char *chunk = heap_caps_malloc(chunk_len + 1,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!chunk) break;
            memcpy(chunk, item.text + start, chunk_len);
            chunk[chunk_len] = '\0';
            pos = start + chunk_len;
            if (chunks && !wait_until_idle()) {
                free(chunk);
                break;
            }
            ESP_LOGI(TAG, "speaking chunk %d (%u bytes, speaker %d)",
                     chunks + 1, (unsigned)chunk_len, item.speaker);
            if (!speak_chunk(base, chunk, item.speaker)) {
                ESP_LOGW(TAG, "chunk %d failed; skipping the rest", chunks + 1);
                free(chunk);
                break;
            }
            free(chunk);
            chunks++;
        }
        free(item.text);
    }
}

/* ------------------------------------------------------------------ */

void voicevox_start(void) {
    if (s_queue) return;
    s_queue = xQueueCreate(VV_QUEUE_LEN, sizeof(vv_item_t));
    if (!s_queue) {
        ESP_LOGE(TAG, "queue allocation failed");
        return;
    }
    if (xTaskCreateWithCaps(vv_task, "voicevox", 10240, NULL, 4, NULL,
                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "task allocation failed");
        vQueueDelete(s_queue);
        s_queue = NULL;
    }
}

bool voicevox_say(const char *text, int speaker) {
    if (!s_queue || !text || !text[0]) return false;
    if (strlen(text) > VOICEVOX_TEXT_MAX) return false;
    char *copy = heap_caps_malloc(strlen(text) + 1,
                                  MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!copy) return false;
    strcpy(copy, text);
    vv_item_t item = {
        .text = copy,
        .speaker = speaker >= 0 ? speaker : vv_default_speaker(),
    };
    if (xQueueSend(s_queue, &item, 0) != pdTRUE) {
        free(copy);
        return false;
    }
    return true;
}

/* ------------------------------------------------------------------ */
/* Link command                                                        */

static cJSON *vv_error(const char *code, const char *message) {
    cJSON *result = cJSON_CreateObject();
    cJSON_AddBoolToObject(result, "ok", false);
    cJSON *error = cJSON_CreateObject();
    cJSON_AddStringToObject(error, "code", code);
    cJSON_AddStringToObject(error, "message", message);
    cJSON_AddItemToObject(result, "error", error);
    return result;
}

cJSON *voicevox_say_command(cJSON *params) {
    cJSON *text = cJSON_GetObjectItem(params, "text");
    if (!cJSON_IsString(text) || !text->valuestring || !text->valuestring[0]) {
        return vv_error("invalid_params", "text is required");
    }
    if (strlen(text->valuestring) > VOICEVOX_TEXT_MAX) {
        return vv_error("invalid_params", "text is too long");
    }
    int speaker = -1;
    cJSON *sp = cJSON_GetObjectItem(params, "speaker");
    if (sp) {
        if (!cJSON_IsNumber(sp) || sp->valuedouble < 0 || sp->valuedouble > INT_MAX
            || sp->valuedouble != (double)sp->valueint) {
            return vv_error("invalid_params", "speaker must be a nonnegative integer");
        }
        speaker = sp->valueint;
    }
    char base[VV_URL_MAX + 1];
    if (!vv_base_url(base, sizeof(base))) {
        return vv_error("not_configured",
                        "no VOICEVOX engine URL set (serial: >vv_url=http://host:50021)");
    }
    if (!voicevox_say(text->valuestring, speaker)) {
        return vv_error("queue_full", "read-aloud queue is full");
    }
    ESP_LOGI(TAG, "voicevox.say queued (%u bytes)",
             (unsigned)strlen(text->valuestring));
    cJSON *result = cJSON_CreateObject();
    cJSON_AddBoolToObject(result, "ok", true);
    cJSON_AddBoolToObject(result, "queued", true);
    cJSON_AddNumberToObject(result, "bytes", (double)strlen(text->valuestring));
    cJSON_AddNumberToObject(result, "speaker",
                            speaker >= 0 ? speaker : vv_default_speaker());
    return result;
}

/* ------------------------------------------------------------------ */
/* Serial console settings (the sdk_token_console dispatcher calls    */
/* this for every '>' line).                                           */

bool voicevox_console_command(const char *line) {
    if (strcmp(line, "vv_test") == 0) {
        char base[VV_URL_MAX + 1];
        bool queued = vv_base_url(base, sizeof(base)) &&
            voicevox_say("音声テストです。Wi-Fiから日本語の読み上げができています。", -1);
        printf("@vv_test %s\n", queued ? "queued" : "error not_configured_or_busy");
        fflush(stdout);
        return true;
    }
    if (strncmp(line, "vv_url=", 7) == 0) {
        const char *url = line + 7;
        size_t n = strlen(url);
        bool ok = n >= 10 && n <= VV_URL_MAX
            && (strncmp(url, "http://", 7) == 0 || strncmp(url, "https://", 8) == 0)
            && !strchr(url, ' ');
        if (!ok) {
            printf("@vv_url error invalid\n");
        } else if (!config_set_str(VV_URL_KEY, url)) {
            printf("@vv_url error storage\n");
        } else {
            ESP_LOGI(TAG, "VOICEVOX engine URL set to %s", url);
            printf("@vv_url ok\n");
        }
        fflush(stdout);
        return true;
    }
    if (strncmp(line, "vv_speaker=", 11) == 0) {
        const char *s = line + 11;
        int v;
        if (!voicevox_speaker_parse(s, &v)) {
            printf("@vv_speaker error invalid\n");
        } else {
            char buf[16];
            snprintf(buf, sizeof(buf), "%d", v);
            if (!config_set_str(VV_SPEAKER_KEY, buf)) {
                printf("@vv_speaker error storage\n");
            } else {
            ESP_LOGI(TAG, "VOICEVOX default speaker set to %d", v);
                printf("@vv_speaker ok\n");
            }
        }
        fflush(stdout);
        return true;
    }
    return false;
}
