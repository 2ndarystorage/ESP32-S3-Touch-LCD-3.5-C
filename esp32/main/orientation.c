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
 * Orientation sensing. See orientation.h.
 *
 * The QMI8658 sits on the board's shared I2C bus at 0x6B. The
 * register sequence mirrors the SDK's own qmi8658_motion.c (checked
 * against Waveshare's examples): +/-2 g, ~21 Hz low-power ODR,
 * polled status. A task polls at 10 Hz, low-passes the sample and
 * settles a new orientation only after the same candidate holds for
 * ~400 ms, so handling noise never flaps the display.
 *
 * Axis map: the panel frame wants gravity as (right, down) in
 * milli-g. The IMU's mounting on this board is not documented, so
 * the map is two named transforms below; the settled sample is
 * logged on every change ("orient: x=.. y=.. z=.. -> .."), which is
 * enough to correct the map from one serial capture if a hold comes
 * out rotated the wrong way.
 */

#include "orientation.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "driver/i2c_master.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "muse_ui.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "orient";

/* Provided by the Waveshare 3.5 board file (its static bus). */
extern i2c_master_bus_handle_t board_waveshare_s3_lcd_35_i2c_bus(void);

#define QMI8658_ADDR 0x6B
#define ORIENT_POLL_MS 100
#define ORIENT_SETTLE_POLLS 4    /* candidate must hold ~400 ms */
#define ORIENT_DOMINANCE 120     /* winner axis >= 1.2x the other (x10) */

static i2c_master_dev_handle_t s_dev;
static orient_t s_current = ORIENT_LANDSCAPE;
static int s_generation;
static bool s_started;
static volatile int s_last_x, s_last_y, s_last_z;
static volatile bool s_have_sample;

static esp_err_t reg_read(uint8_t reg, uint8_t *data, size_t n)
{
    return i2c_master_transmit_receive(s_dev, &reg, 1, data, n, 50);
}

static esp_err_t reg_write(uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    return i2c_master_transmit(s_dev, buf, sizeof(buf), 50);
}

static bool imu_enable(void)
{
    if (s_dev) return true;
    i2c_master_bus_handle_t bus = board_waveshare_s3_lcd_35_i2c_bus();
    if (!bus) return false;
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = QMI8658_ADDR,
        .scl_speed_hz = 400000,
    };
    if (i2c_master_bus_add_device(bus, &cfg, &s_dev) != ESP_OK) {
        s_dev = NULL;
        return false;
    }
    uint8_t id = 0;
    if (reg_read(0x00, &id, 1) != ESP_OK || id != 0x05) {
        ESP_LOGW(TAG, "QMI8658 not answering (id=%u)", id);
        i2c_master_bus_rm_device(s_dev);
        s_dev = NULL;
        return false;
    }
    if (reg_write(0x60, 0xB0) != ESP_OK) return false;   /* reset */
    vTaskDelay(pdMS_TO_TICKS(20));
    uint8_t res = 0;
    if (reg_read(0x4D, &res, 1) != ESP_OK || res != 0x80) return false;
    if (reg_write(0x02, 0x40) != ESP_OK) return false;   /* CTRL1: auto-inc */
    if (reg_write(0x03, 0x0D) != ESP_OK) return false;   /* CTRL2: +-2g, 21 Hz LP */
    if (reg_write(0x08, 0x21) != ESP_OK) return false;   /* CTRL7: accel on, poll */
    ESP_LOGI(TAG, "QMI8658 enabled");
    return true;
}

/* Read one sample in milli-g, sensor coordinates. */
static bool imu_read(int *x, int *y, int *z)
{
    uint8_t status = 0, data[6];
    if (reg_read(0x2E, &status, 1) != ESP_OK || !(status & 1)) return false;
    if (reg_read(0x35, data, sizeof(data)) != ESP_OK) return false;
    int16_t raw[3];
    for (int i = 0; i < 3; i++) {
        raw[i] = (int16_t)((uint16_t)data[2 * i] | ((uint16_t)data[2 * i + 1] << 8));
    }
    *x = raw[0] * 1000 / 16384;
    *y = raw[1] * 1000 / 16384;
    *z = raw[2] * 1000 / 16384;
    return true;
}

/*
 * Sensor -> panel frame. Panel gravity: gx = toward the panel's
 * right edge, gy = toward the panel's bottom edge, in milli-g.
 * An accelerometer at rest reports specific force, +1 g along the
 * axis pointing up, so gravity along an edge is the negation of
 * the raw reading on the axis pointing at that edge. Assumed
 * mounting (to confirm from the change logs on hardware):
 * sensor +X = panel right, sensor +Y = panel top, hence
 * gx = -x and gy = +y. (The earlier map had both signs flipped,
 * which classified every hold rotated 180 degrees.)
 */
static void to_panel(int x, int y, int *gx, int *gy)
{
    *gx = -x;
    *gy = y;
}

static orient_t classify(int gx, int gy, int gz)
{
    int ax = abs(gx), ay = abs(gy), az = abs(gz);
    if (az > ax && az > ay) {
        return s_current;   /* lying flat: keep the last hold */
    }
    if (ay * 10 >= ax * ORIENT_DOMINANCE) {
        return gy > 0 ? ORIENT_LANDSCAPE : ORIENT_UPSIDE_DOWN;
    }
    if (ax * 10 >= ay * ORIENT_DOMINANCE) {
        return gx > 0 ? ORIENT_PORTRAIT_A : ORIENT_PORTRAIT_B;
    }
    return s_current;       /* diagonal: not a hold */
}

static const char *orient_name(orient_t o)
{
    switch (o) {
    case ORIENT_LANDSCAPE: return "landscape";
    case ORIENT_PORTRAIT_A: return "portrait-a";
    case ORIENT_PORTRAIT_B: return "portrait-b";
    case ORIENT_UPSIDE_DOWN: return "upside-down";
    }
    return "?";
}

static void orient_task(void *arg)
{
    (void)arg;
    orient_t candidate = ORIENT_LANDSCAPE;
    int candidate_polls = 0;
    int fx = 0, fy = 0, fz = 0;
    bool filter_valid = false;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(ORIENT_POLL_MS));
        if (!imu_enable()) continue;
        int x, y, z;
        if (!imu_read(&x, &y, &z)) continue;
        if (!filter_valid) {
            fx = x; fy = y; fz = z;
            filter_valid = true;
        } else {
            fx = (fx * 3 + x) / 4;
            fy = (fy * 3 + y) / 4;
            fz = (fz * 3 + z) / 4;
        }
        s_last_x = fx;
        s_last_y = fy;
        s_last_z = fz;
        s_have_sample = true;
        int gx, gy;
        to_panel(fx, fy, &gx, &gy);
        orient_t o = classify(gx, gy, fz);
        if (o == s_current) {
            candidate = o;
            candidate_polls = 0;
            continue;
        }
        if (o == candidate) {
            candidate_polls++;
        } else {
            candidate = o;
            candidate_polls = 1;
        }
        if (candidate_polls >= ORIENT_SETTLE_POLLS) {
            s_current = candidate;
            s_generation++;
            candidate_polls = 0;
            ESP_LOGI(TAG, "orient: x=%d y=%d z=%d -> %s",
                     fx, fy, fz, orient_name(s_current));
            /* UI rotation clockwise from landscape: holding the
             * right edge down (portrait-a) turns the device 90
             * degrees clockwise, so the UI counter-rotates. */
            int degrees = s_current == ORIENT_UPSIDE_DOWN ? 180
                        : s_current == ORIENT_PORTRAIT_A  ? 270
                        : s_current == ORIENT_PORTRAIT_B  ? 90
                                                          : 0;
            muse_ui_set_display_rotation(degrees);
        }
    }
}

void orientation_start(void)
{
    if (s_started) return;
    s_started = true;
    if (xTaskCreateWithCaps(orient_task, "orient", 3072, NULL, 3, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
        s_started = false;
    }
}

orient_t orientation_current(void)
{
    return s_current;
}

int orientation_generation(void)
{
    return s_generation;
}

/* For muse_ui's orientation debug readout: the last filtered raw
 * sample (milli-g, sensor frame) and the settled UI rotation. */
bool muse_orient_debug(int *x, int *y, int *z, int *degrees)
{
    if (!s_have_sample) return false;
    *x = s_last_x;
    *y = s_last_y;
    *z = s_last_z;
    *degrees = s_current == ORIENT_UPSIDE_DOWN ? 180
             : s_current == ORIENT_PORTRAIT_A  ? 270
             : s_current == ORIENT_PORTRAIT_B  ? 90
                                               : 0;
    return true;
}
