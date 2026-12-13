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
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct ble_gatt_svc_def;
struct ble_gap_event;

/*
 * PhotoDongle-compatible photo receive (waveshare-gadget-media DESIGN.md
 * section 3.2): a second GATT service on Link's BLE server, registered as
 * part of the companion services in muse_glue.c.
 *
 *   FFF0  service
 *   FFF1  CTRL (write)        BEGIN / COMMIT / SETTINGS / CLEAR / NEXT /
 *                             PREV / ABORT, as in esp-mosaico-photo
 *   FFF2  DATA (write, write-no-rsp)  file chunks after BEGIN
 *   FFF3  STAT (read, notify) 21 bytes, byte-compatible with the
 *                             PhotoDongle / esp-mosaico-photo layout
 *
 * Received JPEGs land on the SD card in /media/photos and are shown full
 * screen through muse_ui_image_draw().
 *
 * The same module also runs the photo frame screen (DESIGN.md section
 * 3.3): a small button in the Muse screen's bottom-left corner
 * (muse_ui_frame_button_set()) toggles between the Muse screen and a
 * slideshow of the stored photos with a JST clock overlaid (digital
 * or analog pattern, cycled by tapping the clock, kept in NVS). In
 * the frame, a bottom-right button (muse_ui_frame_list_button_set())
 * switches between the slideshow and a thumbnail grid; taps arrive
 * with coordinates through the tap overlay
 * (muse_ui_tap_overlay_set()). A talk or a pairing prompt leaves the
 * frame automatically. photo_rx_start() also starts SNTP
 * (epaper_clock_start()) so the frame's clock sets itself once Wi-Fi
 * is up.
 */

/* The FFF0 service definition (a ble_gatt_svc_def array, one service). */
const struct ble_gatt_svc_def *photo_rx_services(void);

/* GAP events for the photo service, chained after muse_ble_gap_event():
 * tracks the shared connection for STAT notifications and aborts a
 * transfer when the link drops. Always returns 0. */
int photo_rx_gap_event(struct ble_gap_event *ev);

/* Create the receive queue and task. Call once, after
 * ble_server_set_companion(); the SD card is mounted lazily by the task
 * on the first transfer. */
void photo_rx_start(void);

/* Mount the SD card if needed (the same lazy mount the receive task
 * uses) and return ESP_OK when /sdcard is available. Other media
 * modules (music player, text reader) share the card through this. */
int photo_rx_ensure_sd(void);

/* Save a camera JPEG beside the received photos as the next
 * IMG_###.jpg, updating the stored count and current photo. The
 * final path and number are returned when the buffers are given.
 * Safe to call from the camera task; the write goes to a temporary
 * file first and is renamed into place. */
bool photo_rx_save_jpeg(const uint8_t *jpeg, size_t len,
                        char *path_out, size_t path_cap, int *num_out);

/* Show a saved photo full screen (the capture preview). Queued to
 * the receive task, which owns the decoder and display; false when
 * the queue is unavailable. */
bool photo_rx_show_photo(const char *path);

/* Open the photo folder: the frame's thumbnail grid, newest page
 * first. Queued to the receive task like photo_rx_show_photo(). */
bool photo_rx_open_photo_folder(void);

#ifdef __cplusplus
}
#endif

bool photo_rx_camera_begin(void);
bool photo_rx_decode_jpeg(const uint8_t *jpeg, size_t len, uint16_t *fb, int w, int h, int rotation);

/* Whether a displayed SD photo currently follows continuous gravity leveling. */
bool photo_rx_level_status(float *angle);
