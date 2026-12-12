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
 * Voice-note translator (waveshare-gadget-media project): in the
 * Apps hub panel (MUSE_UI_MEDIA_TRANSLATE) the user picks a
 * direction between Japanese, English and Chinese; the next voice
 * note's transcript (the Muse voice session's heard text) is then
 * translated with an online machine-translation endpoint and shown
 * in the panel, original and translation together. A Japanese
 * translation is also spoken through VOICEVOX (the only output
 * language VOICEVOX can pronounce). The note itself still goes to
 * Muse as usual; the translation is a side view of its
 * transcript.
 */

/* Create the translator task and register the panel callback.
 * Call once at startup. */
void translate_start(void);

#ifdef __cplusplus
}
#endif
