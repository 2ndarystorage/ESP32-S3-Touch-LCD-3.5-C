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

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Text reader (waveshare-gadget-media project): the plain-text
 * files in /sdcard/media/texts (received from the phone over the
 * photo channel's BEGIN type 5, or copied to the card directly)
 * are read aloud through VOICEVOX, sentence by sentence, via the
 * shared speech feeder. Controlled from the Apps hub panel
 * (MUSE_UI_MEDIA_READER): the file list, tap to start reading,
 * the header's stop button stops at the next sentence.
 */

/* Create the reader task and register the panel callback.
 * Call once at startup. */
void reader_start(void);

#ifdef __cplusplus
}
#endif
