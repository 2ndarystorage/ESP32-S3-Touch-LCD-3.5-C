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
 * Device orientation from the board's QMI8658 accelerometer
 * (waveshare-gadget-media project), for two features:
 *
 *   - the photo display rotates with the device (portrait photos
 *     shown upright when the device is held portrait), and
 *   - the hourglass timer: flipping the device upside down starts
 *     the countdown.
 *
 * Orientations are named in the panel's frame: LANDSCAPE is the
 * normal desk position (panel 480x320, top edge up). PORTRAIT_A /
 * PORTRAIT_B are the two 90-degree holds; which physical turn each
 * is depends on the IMU's mounting and is fixed by the axis map in
 * orientation.c (the raw sample is logged on every change so the
 * map can be checked against the real board).
 */

typedef enum {
    ORIENT_LANDSCAPE = 0,
    ORIENT_PORTRAIT_A,
    ORIENT_PORTRAIT_B,
    ORIENT_UPSIDE_DOWN,
} orient_t;

/* Start the polling task (10 Hz). Safe to call once at startup; the
 * IMU is enabled lazily once the board's I2C bus exists. */
void orientation_start(void);

/* The last settled orientation (LANDSCAPE until the IMU answers). */
orient_t orientation_current(void);

/* Bumped on every settled orientation change. */
int orientation_generation(void);

#ifdef __cplusplus
}
#endif

/* Continuous counter-clockwise image correction; holds the last angle when flat. */
bool orientation_level(float *degrees, bool *reliable);
