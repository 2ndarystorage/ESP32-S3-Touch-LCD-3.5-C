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
 * MP3 music player (waveshare-gadget-media project): plays the MP3
 * files in /sdcard/media/music (received from the phone over the
 * photo channel's BEGIN type 2, or copied to the card directly)
 * through the board's speaker. Decoding is minimp3; playback goes
 * through the SDK's muse_audio path, so tracks are downmixed and
 * resampled to its 16 kHz mono — the built-in speaker is a small
 * mono unit, and sharing the voice pipeline keeps conversations
 * working: a talk starting stops the music.
 *
 * Controlled from the Apps hub panel (MUSE_UI_MEDIA_MUSIC): the
 * track list, tap to play, the header's stop button stops.
 */

/* Create the player task and register the panel callback.
 * Call once at startup. */
void music_player_start(void);

#ifdef __cplusplus
}
#endif
