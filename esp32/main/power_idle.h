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

/* Deep-sleep the device after it has been asleep on battery (not
 * charging, no USB) for a long stretch. Wake is the board's power_off
 * path: the BOOT button, rebooting into the usual startup. The
 * lighter stages (screen off, LVGL paused, CPU light sleep, Wi-Fi
 * nap) are muse_input's and run long before this. */
void power_idle_start(void);
