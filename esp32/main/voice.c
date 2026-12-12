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

#include "voice.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "button.h"
#include "config_store.h"
#include "led_status.h"
#include "muse_chat.h"
#include "voice_board.h"
#include "voice_muse_chat.h"
#include "voice_player.h"
#if CONFIG_XIAO_WAKEWORD_ENABLE
#include "ww_runner.h"
#include "muse_wakeword.h"
#endif
#if CONFIG_HOMEHUB_VOICE_BOARD_XIAO_SENSE
#include "xiao_tts.h"
#include "xiao_reader_api.h"
extern esp_err_t xiao_wake_chime(void);
extern esp_err_t xiao_recording_end_chime(void);
extern size_t xiao_mic_discard_pending(void);
#endif
#if CONFIG_HOMEHUB_EPAPER_I2C_CHAT
#include "epaper_chat.h"
#endif
#if CONFIG_MUSE_REALTIME_VOICE
#include "muse_voice_call.h"
#include "muse_voice_call_core.h"
#endif

static const char *TAG = "link.voice";

#define KEY_VOLUME          "voice_volume"
#define DEFAULT_VOLUME      60
// Volume change per detent of the dial.
#define VOLUME_STEP         5
// Store a dialled volume once the dial has rested this long.
#define VOLUME_SAVE_MS      2000
#define DIAL_POLL_MS        20

#define CAPTURE_MAX_MS      15000
#define CAPTURE_MIN_MS      300
#define CAPTURE_CHUNK       (VOICE_MIC_RATE / 50)      // 20 ms
#define CAPTURE_MAX         (VOICE_MIC_RATE * CAPTURE_MAX_MS / 1000)
// Keep listening briefly after release so the last word is not clipped.
#define RELEASE_TAIL_MS     250
#define REPLY_CHUNK         (VOICE_PLAYER_RATE / 50)   // 20 ms

typedef enum { EVT_PRESS, EVT_RELEASE } voice_evt_t;

static QueueHandle_t s_events;
static atomic_bool s_ready;
static atomic_int s_volume;

static int load_volume(void) {
    char buf[8];
    if (!config_get_str(KEY_VOLUME, buf, sizeof(buf)) || !buf[0]) return DEFAULT_VOLUME;
    int v = atoi(buf);
    return v < 0 ? 0 : v > 100 ? 100 : v;
}

static bool store_volume(int volume) {
    char buf[8];
    snprintf(buf, sizeof(buf), "%d", volume);
    return config_set_str(KEY_VOLUME, buf);
}

// Set the speaker volume and show it on the ring.
static void apply_volume(int volume) {
    atomic_store(&s_volume, volume);
    voice_board_set_volume(volume);
    led_status_show_volume(volume);
}

// Turns the volume with the dial. On an internal-RAM stack: storing the volume
// writes NVS.
static void dial_task(void *arg) {
    int64_t save_at = 0;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(DIAL_POLL_MS));
        int steps = voice_board_dial_steps();
        if (steps) {
            int volume = atomic_load(&s_volume) + steps * VOLUME_STEP;
            apply_volume(volume < 0 ? 0 : volume > 100 ? 100 : volume);
            save_at = esp_timer_get_time() + VOLUME_SAVE_MS * 1000LL;
        } else if (save_at && esp_timer_get_time() >= save_at) {
            save_at = 0;
            int volume = atomic_load(&s_volume);
            if (store_volume(volume)) ESP_LOGI(TAG, "volume %d", volume);
            else ESP_LOGW(TAG, "volume could not be stored");
        }
    }
}

// Did a press arrive? Releases are dropped.
static bool pressed_again(TickType_t wait) {
    voice_evt_t evt;
    while (xQueueReceive(s_events, &evt, wait) == pdTRUE) {
        if (evt == EVT_PRESS) return true;
        wait = 0;
    }
    return false;
}

// Stream the microphone into the turn until release (plus a tail) or the
// limit. Returns the number of samples, 0 if the capture failed.
static size_t s_held_samples;
static size_t record(void) {
    static int16_t chunk[CAPTURE_CHUNK];
    if (voice_board_mic_start() != ESP_OK) return 0;
    size_t samples = 0;
    s_held_samples = 0;
    int64_t stop_at = 0;
    while (samples < CAPTURE_MAX) {
        voice_evt_t evt;
        if (!stop_at && xQueueReceive(s_events, &evt, 0) == pdTRUE && evt == EVT_RELEASE) {
            s_held_samples = samples;
            stop_at = esp_timer_get_time() + RELEASE_TAIL_MS * 1000LL;
        }
        if (stop_at && esp_timer_get_time() >= stop_at) break;
        int peak = 0;
        size_t got = voice_board_mic_read(chunk, CAPTURE_CHUNK, &peak);
        if (!got) break;
        muse_hatch_turn_audio(chunk, got);
        samples += got;
        led_status_set_level(peak / 12000.0f);
    }
    voice_board_mic_stop();
    if (samples >= CAPTURE_MAX) {
        s_held_samples = samples;
        ESP_LOGI(TAG, "capture limit reached");
    }
    return samples;
}

static bool fail(const char *why) {
    ESP_LOGW(TAG, "turn failed: %s", why);
    led_status_set_voice(LED_VOICE_ERROR);
#if CONFIG_HOMEHUB_EPAPER_I2C_CHAT
    epaper_chat_set_status(NULL);
#endif
    return false;
}

// Play the reply as it arrives. Returns true if a new press interrupted it.
static bool reply(void) {
    static int16_t pcm[REPLY_CHUNK];
    char text[96];
    char incomplete[sizeof(text)] = "";
    bool done = false;
#if CONFIG_HOMEHUB_EPAPER_I2C_CHAT
    bool ep_replying = false;
#endif
    size_t played = 0;
    int64_t t0 = esp_timer_get_time();
    voice_player_begin();
    for (;;) {
        if (pressed_again(0)) {
            muse_hatch_turn_cancel();
            voice_player_stop();
            return true;
        }
        muse_hatch_ev_t ev;
        while ((ev = muse_hatch_turn_event(text, sizeof(text))) != MUSE_HATCH_EV_NONE) {
            switch (ev) {
            case MUSE_HATCH_EV_HEARD:
                ESP_LOGI(TAG, "transcript caption received (%u bytes)", (unsigned)strlen(text));
                led_status_set_voice(LED_VOICE_THINKING);
                /* Transcript display is enqueued by the session immediately,
                 * independently of this caption consumer. */
                break;
            case MUSE_HATCH_EV_REPLY:
                if (!voice_player_started()) led_status_set_voice(LED_VOICE_BUFFERING);
#if CONFIG_HOMEHUB_EPAPER_I2C_CHAT
                if (!ep_replying) {
                    ep_replying = true;
                    if (!voice_player_started()) epaper_chat_set_status("読み上げ待ち");
                }
#endif
                break;
            case MUSE_HATCH_EV_DONE:
                done = true;
                strlcpy(incomplete, text, sizeof(incomplete));
#if CONFIG_HOMEHUB_EPAPER_I2C_CHAT
                {
                    /* Join the turn's reply messages (each kept whole by
                     * the session) into one chat entry. */
                    static char full[1025];
                    size_t used = 0;
                    full[0] = '\0';
                    int n = muse_chat_reply_count();
                    for (int i = 0; i < n && used < sizeof(full) - 1; i++) {
                        const char *part = muse_chat_reply_text(i);
                        if (!part || !part[0]) continue;
                        if (used) full[used++] = '\n';
                        size_t room = sizeof(full) - 1 - used;
                        size_t plen = strlen(part);
                        size_t take = plen < room ? plen : room;
                        memcpy(full + used, part, take);
                        used += take;
                        full[used] = '\0';
                    }
                    if (used) epaper_chat_post(false, full);
                    /* Playback task owns waiting/speaking status. */
                }
#endif
                break;
            case MUSE_HATCH_EV_ERROR:
                voice_player_stop();
                return fail(text);
            default:
                break;
            }
        }
        // After DONE the reply's audio is all decoded; drain what's left.
        size_t n = muse_hatch_turn_read(pcm, REPLY_CHUNK, done ? 0 : 20);
        if (n) {
#if CONFIG_HOMEHUB_VOICE_BOARD_XIAO_SENSE
            // The Hatch backend uses silent PCM only to pace captions.
            // Google TTS owns the physical speaker, including playback status.
            (void)pcm;
#else
            voice_player_write(pcm, n);
#endif
            played += n;
        } else if (done) {
            break;
        }
        if (voice_player_started()) led_status_set_voice(LED_VOICE_SPEAKING);
    }
#if CONFIG_HOMEHUB_VOICE_BOARD_XIAO_SENSE
    while (xiao_tts_pending()) {
        if (pressed_again(pdMS_TO_TICKS(40))) { voice_player_stop(); return true; }
    }
#endif
    voice_player_end();
    while (!voice_player_wait(0)) {
        if (pressed_again(pdMS_TO_TICKS(40))) {
            voice_player_stop();
            return true;
        }
        if (voice_player_started()) led_status_set_voice(LED_VOICE_SPEAKING);
    }
    ESP_LOGI(TAG, "reply: %.1fs of speech, %.1fs total", (double)played / VOICE_PLAYER_RATE,
             (esp_timer_get_time() - t0) / 1e6);
    if (incomplete[0]) return fail(incomplete);
    led_status_set_voice(LED_VOICE_IDLE);
#if CONFIG_HOMEHUB_EPAPER_I2C_CHAT
    epaper_chat_set_status(NULL);
#endif
    return false;
}

#if CONFIG_MUSE_REALTIME_VOICE
// How far the speaker runs behind the player's buffer (DMA), and how long the
// mic stays shut after Muse's voice stops when the call is half duplex.
#define CALL_SPEAKER_LAG_US 80000
#define CALL_TAIL_US        300000
#define CALL_END_WAIT_US    (20LL * 1000000)

// Full duplex only where the XMOS confirms echo cancellation; otherwise the
// mic is shut while Muse is audibly talking.
static bool call_full_duplex(void) {
#if CONFIG_MUSE_REALTIME_VOICE_AEC_DUPLEX
    return voice_board_echo_cancelled();
#else
    return false;
#endif
}

// A realtime call, from a tap until it ends; a press (or the mute switch)
// hangs up. The mic read paces the loop; the player's own task drains the
// reply to the speaker.
static void run_call(void) {
    static int16_t chunk[CAPTURE_CHUNK];
    static int16_t pcm[REPLY_CHUNK];
    char text[96] = "";
    muse_vc_gate_t gate;
    bool duplex = call_full_duplex();
    muse_vc_gate_init(&gate, duplex, CALL_TAIL_US);
    bool live = false, hung_up = false, ended = false;
    int64_t give_up = 0;
    voice_player_stop();
    led_status_set_level(0);
    led_status_set_voice(LED_VOICE_THINKING);
    if (voice_board_mic_start() != ESP_OK) {
        fail("microphone unavailable");
        return;
    }
    voice_player_begin();
    muse_voice_call_start();
    ESP_LOGI(TAG, "call: started (%s duplex)", duplex ? "full" : "half");
    while (!ended) {
        int peak = 0;
        size_t got = voice_board_mic_read(chunk, CAPTURE_CHUNK, &peak);
        int64_t now = esp_timer_get_time();
        // The mute switch is read after the capture and before anything is
        // handed on: a chunk captured while the switch went on is dropped.
        bool muted = voice_board_muted();
        if (got && !muted && live && !hung_up && muse_vc_gate_mic_open(&gate, now)) {
            muse_voice_call_audio(chunk, got);
            led_status_set_level(peak / 12000.0f);
        }
        muse_voice_call_ev_t ev;
        while (!ended && (ev = muse_voice_call_event(text, sizeof(text))) != MUSE_VOICE_CALL_EV_NONE) {
            switch (ev) {
            case MUSE_VOICE_CALL_EV_READY:
                live = true;
                led_status_set_voice(LED_VOICE_LISTENING);
                break;
            case MUSE_VOICE_CALL_EV_ENDED:
                ESP_LOGI(TAG, "call: %s", text);
                ended = true;
                break;
            default:
                break;
            }
        }
        if (ended) break;
        bool press = false;
        voice_evt_t evt;
        while (xQueueReceive(s_events, &evt, 0) == pdTRUE) press |= evt == EVT_PRESS;
        if (!hung_up && (press || muted || !got)) {
            ESP_LOGI(TAG, "call: hanging up (%s)", press ? "press" : muted ? "muted" : "microphone failed");
            hung_up = true;
            give_up = now + CALL_END_WAIT_US;
            muse_voice_call_end();
            voice_player_stop();
            led_status_set_voice(LED_VOICE_THINKING);
        }
        if (hung_up) {
            if (now > give_up) {
                ESP_LOGW(TAG, "call: no word that it ended");
                break;
            }
            if (!got) vTaskDelay(pdMS_TO_TICKS(20));   // no mic to pace the loop
            continue;
        }
        // Move what has arrived to the player (up to 200 ms per pass).
        for (int i = 0; i < 10; i++) {
            bool flushed = false;
            size_t n = muse_voice_call_read(pcm, REPLY_CHUNK, &flushed);
            if (flushed) {
                // The caller barged in: drop what the player still holds.
                voice_player_begin();
                muse_vc_gate_flush(&gate, now);
            }
            if (!n) break;
            int64_t queued = (int64_t)voice_player_queued() * 1000000 / VOICE_PLAYER_RATE;
            muse_vc_gate_playout(&gate, pcm, n, now, queued + CALL_SPEAKER_LAG_US);
            voice_player_write(pcm, n);
        }
        if (live) {
            led_status_set_voice(muse_vc_gate_mic_open(&gate, now) ? LED_VOICE_LISTENING : LED_VOICE_SPEAKING);
        }
    }
    voice_board_mic_stop();
    led_status_set_level(0);
    if (ended && !hung_up) {
        // Muse ended it (a goodbye, say): let what it already said finish.
        bool flushed;
        size_t n;
        while ((n = muse_voice_call_read(pcm, REPLY_CHUNK, &flushed)) > 0) voice_player_write(pcm, n);
        voice_player_end();
        while (!voice_player_wait(0)) {
            if (pressed_again(pdMS_TO_TICKS(40))) break;
        }
    }
    voice_player_stop();
    led_status_set_voice(LED_VOICE_IDLE);
}
#endif

// Returns true if a new press interrupted the turn.
static bool run_turn(void) {
    voice_player_stop();
    led_status_set_level(0);
    led_status_set_voice(LED_VOICE_LISTENING);
#if CONFIG_HOMEHUB_EPAPER_I2C_CHAT
    epaper_chat_set_status("Listening");
#endif
    muse_hatch_turn_begin();
    size_t samples = record();
    if (samples < VOICE_MIC_RATE * CAPTURE_MIN_MS / 1000
#if CONFIG_MUSE_REALTIME_VOICE
        || s_held_samples < VOICE_MIC_RATE * CAPTURE_MIN_MS / 1000
#endif
    ) {
        muse_hatch_turn_cancel();
        if (!samples) return fail("microphone unavailable");
#if CONFIG_MUSE_REALTIME_VOICE
        // A tap: a call, beside holding for a note.
        if (muse_voice_call_ready()) {
            run_call();
            return false;
        }
#endif
        ESP_LOGI(TAG, "press too short");
        led_status_set_voice(LED_VOICE_IDLE);
        return false;
    }
    ESP_LOGI(TAG, "recorded %.1fs", (double)samples / VOICE_MIC_RATE);
    led_status_set_voice(LED_VOICE_TRANSCRIBING);
#if CONFIG_HOMEHUB_EPAPER_I2C_CHAT
    epaper_chat_set_status("読み上げ待ち");
#endif
    muse_hatch_turn_end();
    return reply();
}

// Runs on the button task. Claims the press only when a turn can run, so the
// button keeps its setup role otherwise.
static bool on_press(bool pressed) {
    if (pressed) {
        if (!atomic_load(&s_ready) || voice_board_muted()) return false;
        voice_hatch_refresh();
        if (!muse_hatch_ready()) return false;
    }
    voice_evt_t evt = pressed ? EVT_PRESS : EVT_RELEASE;
    xQueueSend(s_events, &evt, 0);
    return true;
}

#if CONFIG_HOMEHUB_VOICE_BOARD_XIAO_SENSE && CONFIG_MUSE_REALTIME_VOICE
bool voice_xiao_test_call(void) {
    if (!on_press(true)) return false;
    vTaskDelay(pdMS_TO_TICKS(100));
    return on_press(false);
}
#endif

#if CONFIG_XIAO_WAKEWORD_ENABLE
static atomic_bool s_wake_listening = true;
void xiao_wake_set_enabled(bool enabled) { atomic_store(&s_wake_listening,enabled); }
bool xiao_wake_is_enabled(void) { return atomic_load(&s_wake_listening); }
static atomic_bool s_wake_ready;
static atomic_uint s_wake_count;
bool xiao_wake_console(const char *line) {
    if (!strcmp(line, "wake.on")) atomic_store(&s_wake_listening, true);
    else if (!strcmp(line, "wake.off")) atomic_store(&s_wake_listening, false);
    else if (strcmp(line, "wake")) return false;
    printf("@wake listening=%d ready=%d detections=%u\n",
           atomic_load(&s_wake_listening), atomic_load(&s_wake_ready), atomic_load(&s_wake_count));
    fflush(stdout);
    return true;
}

/* Buffer locally until speech ends: a wake with no speech uploads nothing.
 * Return 2 when a physical press takes over, 1 after a sent turn, 0 on cancel. */
static int wake_record(void) {
    const size_t capacity = VOICE_MIC_RATE * 18;
    int16_t *audio = heap_caps_malloc(capacity * sizeof(*audio), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!audio) return 0;
    // Keep the already-settled microphone running across the cue; restarting
    // PDM here can produce a transient that falsely starts the silence timer.
    if (voice_board_mic_start() != ESP_OK) { free(audio); return 0; }
    // Delay the start cue and capture by an additional half second.
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_err_t chime = xiao_wake_chime();
    if (chime != ESP_OK) ESP_LOGW(TAG, "recording start cue failed: %s", esp_err_to_name(chime));
    vTaskDelay(pdMS_TO_TICKS(40));  // drain the final I2S DMA samples
    size_t discarded = xiao_mic_discard_pending();
    ESP_LOGI(TAG, "wake: recording ready (start cue played, discarded %u buffered samples)", (unsigned)discarded);
#if CONFIG_HOMEHUB_EPAPER_I2C_CHAT
    epaper_chat_set_status("Listening");
#endif
    muse_wakeword_core_t core;
    muse_wakeword_config_t capture_config = muse_wakeword_default_config();
    capture_config.end_silence_chunks = muse_wakeword_ms_to_chunks(1700);
    muse_wakeword_core_init(&core, &capture_config);
    ESP_LOGI(TAG, "wake: timing start_extra_ms=500 end_silence_ms=1700");
    muse_wakeword_input_t input = {.event=WW_EVENT_WAKE, .enabled=true};
    muse_wakeword_core_tick(&core, &input);
    size_t used = 0;
    unsigned voiced_chunks = 0;
    int result = 0;
    while (used + CAPTURE_CHUNK <= capacity) {
        if (pressed_again(0)) { result = 2; break; }
        if (!atomic_load(&s_wake_listening) || !muse_hatch_ready()) break;
        int peak;
        size_t got = voice_board_mic_read(audio + used, CAPTURE_CHUNK, &peak);
        if (got != CAPTURE_CHUNK) break;
        input.event = WW_EVENT_NONE;
        input.voiced = muse_wakeword_energy_voiced(audio + used, got, MUSE_WAKEWORD_ENERGY_RMS_DEFAULT);
        if (input.voiced) voiced_chunks++;
        used += got;
        uint32_t action = muse_wakeword_core_tick(&core, &input);
        if (action & MUSE_WW_ACTION_CANCELLED) break;
        if (action & MUSE_WW_ACTION_SUBMITTED) { result = 1; break; }
    }
    voice_board_mic_stop();
    ESP_LOGI(TAG, "wake: capture %.2fs, voiced_chunks=%u, result=%d", (double)used / VOICE_MIC_RATE, voiced_chunks, result);
    if (result != 2) {
        esp_err_t ended = xiao_recording_end_chime();
        ESP_LOGI(TAG, "wake: recording ended, end cue %s", esp_err_to_name(ended));
    }
#if CONFIG_HOMEHUB_EPAPER_I2C_CHAT
    epaper_chat_set_status(result == 1 ? "読み上げ待ち" : NULL);
#endif
    if (result == 1) {
        muse_hatch_turn_begin();
        size_t off = 0;
        int64_t deadline = esp_timer_get_time() + 30LL * 1000000;
        while (off < used && esp_timer_get_time() < deadline) {
            size_t n = used-off < CAPTURE_CHUNK ? used-off : CAPTURE_CHUNK;
            off += muse_hatch_turn_audio_wait(audio+off, n, 200);
        }
        if (off == used) {
            ESP_LOGI(TAG, "wake: sending %.1fs", (double)used/VOICE_MIC_RATE);
            muse_hatch_turn_end();
        } else { muse_hatch_turn_cancel(); result = 0; }
    } else ESP_LOGI(TAG, "wake: cancelled without upload");
    free(audio);
    return result;
}
#endif

static void voice_task(void *arg) {
    if (voice_board_init() != ESP_OK || voice_player_init() != ESP_OK) {
        ESP_LOGE(TAG, "audio hardware unavailable; voice chat disabled");
        vTaskSuspend(NULL);
        return;
    }
    voice_board_set_volume(atomic_load(&s_volume));
    atomic_store(&s_ready, true);
    if (xTaskCreate(dial_task, "dial", 3072, NULL, 3, NULL) != pdPASS) {
        ESP_LOGW(TAG, "no memory for the dial");
    }
    ESP_LOGI(TAG, "ready");

#if CONFIG_XIAO_WAKEWORD_ENABLE
    const ww_config_t wake_config = {.sample_rate_hz=VOICE_MIC_RATE, .sensitivity=WW_SENSITIVITY_DEFAULT, .vad=WW_VAD_ENERGY};
    ww_runner_t *runner = ww_runner_create(&wake_config);
    atomic_store(&s_wake_ready, runner && ww_runner_ok(runner));
    ESP_LOGI(TAG, "Hey Muse detector %s", atomic_load(&s_wake_ready) ? "ready" : "unavailable; BOOT still works");
    int16_t wake_chunk[CAPTURE_CHUNK];
#endif
    for (;;) {
#if CONFIG_XIAO_WAKEWORD_ENABLE
        bool button = pressed_again(0);
        if (!button && atomic_load(&s_wake_ready) && atomic_load(&s_wake_listening) && muse_hatch_ready() && !xiao_reader_is_busy()) {
            if (voice_board_mic_start() == ESP_OK) {
                int peak;
                size_t got = voice_board_mic_read(wake_chunk, CAPTURE_CHUNK, &peak);
                if (got && ww_runner_feed(runner, wake_chunk, got) == WW_EVENT_WAKE) {
                    atomic_fetch_add(&s_wake_count, 1);
                    ESP_LOGI(TAG, "Hey Muse detected");
                    int action = wake_record();
                    if (action == 1) button = reply();
                    else button = action == 2;
                    ww_runner_reset(runner);
                    vTaskDelay(pdMS_TO_TICKS(400));
                }
            }
        } else if (!button) {
            voice_board_mic_stop();
            ww_runner_reset(runner);
            vTaskDelay(pdMS_TO_TICKS(40));
        }
        if (!button) continue;
        voice_board_mic_stop();
#else
        if (!pressed_again(portMAX_DELAY)) continue;
#endif
        while (run_turn()) {}
#if CONFIG_XIAO_WAKEWORD_ENABLE
        ww_runner_reset(runner);
#endif
    }
}

void voice_init(void) {
#if CONFIG_HOMEHUB_VOICE_BOARD_XIAO_SENSE
    xiao_tts_init();
#endif
    s_events = xQueueCreate(8, sizeof(voice_evt_t));
    if (!s_events) {
        ESP_LOGE(TAG, "no memory for voice chat");
        return;
    }
    atomic_store(&s_volume, load_volume());
    voice_hatch_refresh();
    muse_hatch_start();
    // The stack is in PSRAM, so the task must not touch flash (NVS): pairing
    // needs an 8 KB internal block for its TLS task.
    if (xTaskCreateWithCaps(voice_task, "voice", 12288, NULL, 4, NULL, MALLOC_CAP_SPIRAM) != pdPASS) {
        ESP_LOGE(TAG, "failed to start voice chat");
        return;
    }
    button_set_press_cb(on_press);
}

cJSON *voice_configure_command(cJSON *params) {
    cJSON *volume = cJSON_GetObjectItem(params, "volume");
    const char *why = NULL;
    if (volume) {
        if (!cJSON_IsNumber(volume) || volume->valueint < 0 || volume->valueint > 100) {
            why = "volume must be 0-100";
        } else {
            if (!store_volume(volume->valueint)) why = "volume could not be stored";
            else if (atomic_load(&s_ready)) apply_volume(volume->valueint);
            else atomic_store(&s_volume, volume->valueint);
        }
    }

    cJSON *result = cJSON_CreateObject();
    if (why) {
        cJSON_AddBoolToObject(result, "ok", false);
        cJSON *error = cJSON_CreateObject();
        cJSON_AddStringToObject(error, "code", "invalid_params");
        cJSON_AddStringToObject(error, "message", why);
        cJSON_AddItemToObject(result, "error", error);
        return result;
    }
    cJSON_AddBoolToObject(result, "ok", true);
    cJSON_AddNumberToObject(result, "volume", atomic_load(&s_volume));
    return result;
}

#if CONFIG_HOMEHUB_VOICE_BOARD_XIAO_SENSE
/* speak.text: speak an externally supplied text (e.g. a scheduled digest
 * Muse sends through the command channel). The text goes through the
 * same queued TTS path as chat replies; the body is never logged, only
 * its byte count. */
#define SPEAK_TEXT_MAX 2000

cJSON *speak_text_command(cJSON *params) {
    cJSON *text = cJSON_GetObjectItem(params, "text");
    const char *why = NULL;
    const char *code = "invalid_params";
    size_t len = 0;
    if (!cJSON_IsString(text) || !text->valuestring || !text->valuestring[0]) {
        why = "text is required";
    } else {
        len = strlen(text->valuestring);
        if (len > SPEAK_TEXT_MAX) {
            why = "text is too long";
        } else if (!xiao_tts_submit(text->valuestring)) {
            code = "tts_unavailable";
            why = "TTS is not ready or its queue is full";
        }
    }

    cJSON *result = cJSON_CreateObject();
    if (why) {
        cJSON_AddBoolToObject(result, "ok", false);
        cJSON *error = cJSON_CreateObject();
        cJSON_AddStringToObject(error, "code", code);
        cJSON_AddStringToObject(error, "message", why);
        cJSON_AddItemToObject(result, "error", error);
        return result;
    }
    ESP_LOGI(TAG, "speak.text queued (%u bytes)", (unsigned)len);
#if CONFIG_HOMEHUB_EPAPER_I2C_CHAT
    epaper_chat_post(false, text->valuestring);
#endif
    cJSON_AddBoolToObject(result, "ok", true);
    cJSON_AddBoolToObject(result, "queued", true);
    cJSON_AddNumberToObject(result, "bytes", (double)len);
    return result;
}
#endif
