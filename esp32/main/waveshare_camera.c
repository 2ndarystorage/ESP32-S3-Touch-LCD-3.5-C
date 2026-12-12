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

/*
 * Waveshare ESP32-S3-Touch-LCD-3.5-C built-in OV5640 camera.
 *
 * Pins follow Waveshare's Arduino camera sample for this board and
 * xiaozhi-esp32's board config (main/boards/waveshare/
 * esp32-s3-touch-lcd-3.5): XCLK GPIO38, data D0..D7 on
 * 45/47/48/46/42/40/39/21, VSYNC 17, HREF 18, PCLK 41, no PWDN or
 * RESET line. SCCB shares the board I2C bus (SDA 8 / SCL 7, port 0)
 * with the PMIC, touch and codec, so esp32-camera is told to use
 * the already-configured bus instead of creating its own. The
 * camera rails (AXP2101 BLDO1 1.5 V, BLDO2 2.8 V) are already up
 * from the board init. XCLK uses LEDC timer/channel 1: timer 0 /
 * channel 0 drives the backlight.
 *
 * One capture at a time on its own task: init, discard two frames
 * while exposure settles, copy the JPEG out, deinit. The photo is
 * saved through photo_rx (next IMG_###.jpg in the photo folder),
 * previewed full screen, and kept in PSRAM until the AI button
 * sends it (base64, with the typed text) or the next capture
 * replaces it.
 */

#include "waveshare_camera.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_camera.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"

#include "muse_chat.h"
#include "muse_state.h"
#include "muse_ui.h"
#include "photo_rx.h"

static const char *TAG = "waveshare_camera";

#define AI_TEXT_MAX 512

typedef enum {
    CAM_MSG_CAPTURE,
    CAM_MSG_AI_SEND,
} cam_msg_type_t;

typedef struct {
    cam_msg_type_t type;
    char text[AI_TEXT_MAX];
} cam_msg_t;

static QueueHandle_t s_queue;

/* The last capture, kept for the AI send (camera task only). */
static uint8_t *s_last_jpeg;
static size_t s_last_len;
static char s_last_path[64];

static void show_status(const char *body)
{
    muse_ui_media_show_text(MUSE_UI_MEDIA_CAMERA, "カメラ", body);
}

static bool capture_jpeg(uint8_t **jpeg_out, size_t *len_out)
{
    const camera_config_t cfg = {
        .pin_pwdn = -1,
        .pin_reset = -1,
        .pin_xclk = 38,
        .pin_sccb_sda = -1,   /* share the board I2C bus */
        .pin_sccb_scl = -1,
        .pin_d7 = 21,
        .pin_d6 = 39,
        .pin_d5 = 40,
        .pin_d4 = 42,
        .pin_d3 = 46,
        .pin_d2 = 48,
        .pin_d1 = 47,
        .pin_d0 = 45,
        .pin_vsync = 17,
        .pin_href = 18,
        .pin_pclk = 41,
        .xclk_freq_hz = 10000000,
        .ledc_timer = LEDC_TIMER_1,
        .ledc_channel = LEDC_CHANNEL_1,
        .pixel_format = PIXFORMAT_JPEG,
        .frame_size = FRAMESIZE_SVGA,   /* 800x600 */
        .jpeg_quality = 12,
        .fb_count = 1,
        .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_WHEN_EMPTY,
        .sccb_i2c_port = 0,
        .jpeg_buffer_size = 192 * 1024,
    };
    esp_err_t err = esp_camera_init(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "camera init failed: %s", esp_err_to_name(err));
        return false;
    }
    sensor_t *sensor = esp_camera_sensor_get();
    if (sensor) {
        ESP_LOGI(TAG, "camera sensor PID 0x%04x", sensor->id.PID);
    }
    /* Discard two frames while auto-exposure settles. */
    for (int i = 0; i < 2; i++) {
        camera_fb_t *frame = esp_camera_fb_get();
        if (frame) {
            esp_camera_fb_return(frame);
        }
        vTaskDelay(pdMS_TO_TICKS(250));
    }
    camera_fb_t *frame = esp_camera_fb_get();
    bool ok = false;
    if (!frame || frame->format != PIXFORMAT_JPEG || frame->len < 4 ||
        frame->buf[0] != 0xFF || frame->buf[1] != 0xD8 ||
        frame->buf[frame->len - 2] != 0xFF ||
        frame->buf[frame->len - 1] != 0xD9) {
        ESP_LOGW(TAG, "camera returned no JPEG frame");
    } else {
        uint8_t *copy = heap_caps_malloc(frame->len, MALLOC_CAP_SPIRAM);
        if (copy) {
            memcpy(copy, frame->buf, frame->len);
            *jpeg_out = copy;
            *len_out = frame->len;
            ok = true;
            ESP_LOGI(TAG, "captured %ux%u JPEG, %u bytes",
                     (unsigned)frame->width, (unsigned)frame->height,
                     (unsigned)frame->len);
        } else {
            ESP_LOGW(TAG, "no PSRAM for the captured JPEG");
        }
    }
    if (frame) {
        esp_camera_fb_return(frame);
    }
    esp_camera_deinit();
    return ok;
}

static void ai_send_cb(const char *text);

static void do_capture(void)
{
    muse_ui_photo_ai_set_callback(NULL);
    heap_caps_free(s_last_jpeg);
    s_last_jpeg = NULL;
    s_last_len = 0;
    s_last_path[0] = '\0';
    show_status("撮影中…");

    uint8_t *jpeg = NULL;
    size_t len = 0;
    if (!capture_jpeg(&jpeg, &len)) {
        show_status("撮影に失敗しました。\nカメラを確認して、もう一度お試しください。");
        return;
    }
    int num = 0;
    if (!photo_rx_save_jpeg(jpeg, len, s_last_path, sizeof(s_last_path),
                            &num)) {
        heap_caps_free(jpeg);
        show_status("SDカードへ保存できませんでした。\nカードを確認してください。");
        return;
    }
    s_last_jpeg = jpeg;
    s_last_len = len;
    muse_ui_media_close();
    /* Arm the AI button first; the preview draw does not disarm it. */
    muse_ui_photo_ai_set_callback(ai_send_cb);
    if (!photo_rx_show_photo(s_last_path)) {
        ESP_LOGW(TAG, "preview queue unavailable for %s", s_last_path);
    }
}

static void do_ai_send(const char *text)
{
    if (!s_last_jpeg || s_last_len == 0) {
        muse_ui_photo_ai_status("送信する写真がありません");
        return;
    }
    if (!muse_hatch_ready()) {
        muse_ui_photo_ai_status("Museに接続できていません");
        return;
    }
    size_t b64_cap = 4 * ((s_last_len + 2) / 3) + 1;
    if (b64_cap - 1 > MUSE_CHAT_PHOTO_MAX) {
        muse_ui_photo_ai_status("画像が大きすぎて送信できません");
        return;
    }
    char *b64 = heap_caps_malloc(b64_cap, MALLOC_CAP_SPIRAM);
    char *text_copy = strdup(text ? text : "");
    size_t written = 0;
    if (!b64 || !text_copy ||
        mbedtls_base64_encode((unsigned char *)b64, b64_cap, &written,
                              s_last_jpeg, s_last_len) != 0) {
        heap_caps_free(b64);
        free(text_copy);
        muse_ui_photo_ai_status("送信の準備に失敗しました");
        return;
    }
    b64[written] = '\0';
    muse_state_set_asleep(false);   /* the voice task plays the reply */
    if (!muse_chat_image_turn(text_copy, b64, written)) {
        /* Ownership passed either way. */
        muse_ui_photo_ai_status("AIが使用中です。少し待ってください");
        return;
    }
    ESP_LOGI(TAG, "photo sent to AI: %s (%u JPEG bytes, %u text bytes)",
             s_last_path, (unsigned)s_last_len,
             (unsigned)strlen(text ? text : ""));
    muse_ui_photo_ai_set_callback(NULL);
    heap_caps_free(s_last_jpeg);
    s_last_jpeg = NULL;
    s_last_len = 0;
}

/* LVGL task: hand the typed text to the camera task. */
static void ai_send_cb(const char *text)
{
    cam_msg_t msg = { .type = CAM_MSG_AI_SEND };
    snprintf(msg.text, sizeof(msg.text), "%s", text ? text : "");
    if (!s_queue || xQueueSend(s_queue, &msg, 0) != pdTRUE) {
        muse_ui_photo_ai_status("AIが使用中です。少し待ってください");
    }
}

/* LVGL task: hand panel events to the camera task. */
static void camera_ui_cb(muse_ui_media_event_t ev, int index)
{
    if (ev == MUSE_UI_MEDIA_EV_OPEN) {
        static const char *const items[] = {
            "写真を撮る",
            "データフォルダを開く",
        };
        muse_ui_media_show_list(MUSE_UI_MEDIA_CAMERA, "カメラ", items, 2);
    } else if (ev == MUSE_UI_MEDIA_EV_ITEM && index == 0) {
        cam_msg_t msg = { .type = CAM_MSG_CAPTURE };
        if (s_queue && xQueueSend(s_queue, &msg, 0) == pdTRUE) {
            muse_ui_media_close();
        } else {
            show_status("カメラが使用中です。");
        }
    } else if (ev == MUSE_UI_MEDIA_EV_ITEM && index == 1) {
        muse_ui_media_close();
        (void)photo_rx_open_photo_folder();
    }
}

static void camera_task(void *arg)
{
    (void)arg;
    for (;;) {
        cam_msg_t msg;
        if (xQueueReceive(s_queue, &msg, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (msg.type == CAM_MSG_CAPTURE) {
            do_capture();
        } else if (msg.type == CAM_MSG_AI_SEND) {
            do_ai_send(msg.text);
        }
    }
}

void waveshare_camera_start(void)
{
    static bool started;
    if (started) {
        return;
    }
    started = true;
    s_queue = xQueueCreate(4, sizeof(cam_msg_t));
    if (!s_queue ||
        xTaskCreateWithCaps(camera_task, "waveshare_cam", 8192, NULL, 4, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "camera task start failed");
        return;
    }
    muse_ui_media_set_callback(MUSE_UI_MEDIA_CAMERA, camera_ui_cb);
    ESP_LOGI(TAG, "OV5640 camera ready (APPS > カメラ)");
}
