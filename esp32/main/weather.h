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
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Weather for the photo frame's clock band (waveshare-gadget-media
 * project): current conditions, the current temperature and today's
 * and tomorrow's high/low, fetched from Open-Meteo (no API key) for
 * the location configured in Kconfig (the Kawasaki Takatsu / Setagaya
 * area by default). The frame's pixel font is ASCII-only, so the line
 * is English: "Rain 18C H21 L12  Tmr Clear H22 L13".
 */

/* Create the fetch task. Call once at startup. */
void weather_start(void);

/* Ask for a refresh if the data is missing or older than 30 minutes.
 * Non-blocking; called when the photo frame opens. */
void weather_request(void);

/* Bumped every time new data lands, so the frame can redraw its
 * clock band without polling the data itself. */
int weather_generation(void);

/* Format the one-line summary into `out`. False while no fetch has
 * succeeded yet (the frame then draws no weather line). */
bool weather_line(char *out, size_t cap);

#ifdef __cplusplus
}
#endif
