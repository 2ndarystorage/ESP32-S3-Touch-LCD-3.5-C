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

#pragma once

#include <stdbool.h>

#include "cJSON.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * VOICEVOX read-aloud (waveshare-gadget-media project): this firmware is a
 * client of a VOICEVOX ENGINE running on a host on the LAN (a Mac mini,
 * standard port 50021); VOICEVOX itself never runs on the ESP32.
 *
 *   voicevox.say {text, speaker?}  Link command (app.c routes it here):
 *                                  queue the text; a worker task waits for
 *                                  the conversation to end, then per
 *                                  sentence POSTs /audio_query and
 *                                  /synthesis to the engine and plays the
 *                                  WAV (24 kHz mono) through muse_audio,
 *                                  resampled to its 16 kHz.
 *
 * Engine settings live in NVS (config_store) and are set over the serial
 * console, the same way as the SDK token:
 *
 *   >vv_url=http://192.168.1.10:50021   engine base URL, no trailing slash
 *   >vv_speaker=3                       default speaker (style) id
 *
 * With no engine URL configured, say requests are refused with
 * not_configured and nothing is fetched or played.
 */

#define VOICEVOX_SPEAKER_DEFAULT 3   /* Zundamon, normal style */
#define VOICEVOX_TEXT_MAX 2000       /* bytes of UTF-8, as speak.text */

/* Create the queue and the worker task. Call once at startup. */
void voicevox_start(void);

/* Queue `text` for read-aloud. speaker < 0 uses the configured default.
 * Copies the text. False when the queue is full or text is invalid. */
bool voicevox_say(const char *text, int speaker);

/* Link command handler for voicevox.say (params: text, speaker?). */
cJSON *voicevox_say_command(cJSON *params);

/* Serial console commands (vv_url=..., vv_speaker=...). True when the
 * line was one of ours, handled or not. */
bool voicevox_console_command(const char *line);

#ifdef __cplusplus
}
#endif
