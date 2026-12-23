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
 * On-device news browser (waveshare-gadget-media project): the NEWS
 * corner button in the Muse UI opens a panel with 20 categories of
 * Japanese headlines. This module owns the data side: it fetches each
 * category's RSS feed over Wi-Fi (NHK and Google News), parses the
 * items, caches them in PSRAM for 10 minutes and drives the panel
 * through the muse_ui_news_* API. The panel itself (buttons, list,
 * text page) lives in muse_ui.
 */

/* Register the UI event callback and create the worker task. Call
 * once at startup. */
void news_view_start(void);
/* Queue the same three-headline digest as the hourly read-aloud. */
bool news_view_speak_headlines(void);

#ifdef __cplusplus
}
#endif
