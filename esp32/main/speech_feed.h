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

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Speech feeder (waveshare-gadget-media project): hands a list of
 * texts to VOICEVOX one at a time, waiting while its queue is full,
 * so long sequences (a category of news headlines, a whole text
 * file) are read aloud in order without dropping any. The texts are
 * copied. One feed runs at a time; starting a new one replaces the
 * old. Stopping ends the feed at the next text boundary (utterances
 * already inside VOICEVOX still play out; it has no flush).
 */

typedef void (*speech_feed_done_cb)(void *ctx);

/* Create the feeder task. Call once at startup. */
void speech_feed_start(void);

/* Feed `count` texts (each at most ~1800 bytes) in order. The done
 * callback runs on the feeder task when the last text is queued
 * (or the feed is stopped). False when busy allocating. */
bool speech_feed_play(const char *const *texts, int count,
                      speech_feed_done_cb done, void *ctx);

/* Stop the current feed at the next text boundary. */
void speech_feed_stop(void);

/* True while a feed is running. */
bool speech_feed_active(void);

#ifdef __cplusplus
}
#endif
