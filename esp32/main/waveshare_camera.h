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
 * Waveshare ESP32-S3-Touch-LCD-3.5-C built-in OV5640 camera
 * (CONFIG_HOMEHUB_WAVESHARE_CAMERA): the APPS panel's camera row
 * captures an SVGA JPEG, saves it with the received photos on the
 * SD card (/media/photos/IMG_###.jpg, browsable in the photo
 * folder), previews it full screen, and arms the AI button over
 * the preview for sending it to Muse with optional typed text.
 */

/* Register the APPS callback and start the camera task. Call once,
 * after photo_rx_start(). */
void waveshare_camera_start(void);

#ifdef __cplusplus
}
#endif
