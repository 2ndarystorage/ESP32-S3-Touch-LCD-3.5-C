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
 * The last power stage. Auto-sleep darkens the screen after the
 * configured idle time; on battery muse_input then pauses LVGL,
 * light-sleeps the CPU between polls and naps Wi-Fi. If the device
 * stays asleep on battery for DEEP_SLEEP_AFTER_S, drop to deep
 * sleep instead: the PMIC and RTC keep time, everything else is
 * off, and the BOOT button wakes it (a reboot). USB power or
 * charging resets the clock, so a plugged-in device never deep
 * sleeps and periodic work (the news murmur) keeps running.
 */

#include "power_idle.h"

#include <stdbool.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "muse_board.h"
#include "muse_state.h"

static const char *TAG = "power_idle";

#define DEEP_SLEEP_AFTER_S (10 * 60)
#define CHECK_MS 10000

static bool s_started;

static void power_idle_task(void *arg)
{
    (void)arg;
    int asleep_s = 0;
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(CHECK_MS));
        muse_power_t p = muse_state_power();
        bool resting = muse_state_asleep() && muse_state_on_battery()
                       && !p.charging && !p.usb;
        if (!resting) {
            asleep_s = 0;
            continue;
        }
        asleep_s += CHECK_MS / 1000;
        if (asleep_s < DEEP_SLEEP_AFTER_S) {
            continue;
        }
        const muse_board_t *board = muse_board_get();
        if (!board || !board->power_off) {
            asleep_s = 0;
            continue;
        }
        ESP_LOGI(TAG, "asleep on battery %d min; deep sleeping "
                      "(BOOT button wakes)", asleep_s / 60);
        board->power_off();   /* does not return */
        asleep_s = 0;
    }
}

void power_idle_start(void)
{
    if (s_started) return;
    s_started = true;
    if (xTaskCreateWithCaps(power_idle_task, "power_idle", 3072, NULL, 2,
                            NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
        != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
        s_started = false;
    }
}
