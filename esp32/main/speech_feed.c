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

/* Speech feeder. See speech_feed.h. */

#include "speech_feed.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "voicevox.h"

static const char *TAG = "speech_feed";

typedef struct {
    char **texts;
    int count;
    speech_feed_done_cb done;
    void *ctx;
} feed_job_t;

static QueueHandle_t s_queue;
static volatile bool s_stop;
static volatile bool s_active;

static void feed_task(void *arg)
{
    (void)arg;
    feed_job_t job;
    while (true) {
        if (xQueueReceive(s_queue, &job, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        s_stop = false;
        s_active = true;
        for (int i = 0; i < job.count && !s_stop; i++) {
            /* VOICEVOX's queue is short; wait for room rather than
             * dropping the text. */
            while (!voicevox_say(job.texts[i], -1)) {
                if (s_stop) break;
                vTaskDelay(pdMS_TO_TICKS(700));
            }
            vTaskDelay(pdMS_TO_TICKS(250));
        }
        for (int i = 0; i < job.count; i++) {
            heap_caps_free(job.texts[i]);
        }
        heap_caps_free(job.texts);
        s_active = false;
        if (job.done) {
            job.done(job.ctx);
        }
    }
}

void speech_feed_start(void)
{
    if (s_queue) return;
    s_queue = xQueueCreate(2, sizeof(feed_job_t));
    if (!s_queue) {
        ESP_LOGE(TAG, "queue create failed");
        return;
    }
    if (xTaskCreateWithCaps(feed_task, "speech_feed", 4096, NULL, 4, NULL, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
        vQueueDelete(s_queue);
        s_queue = NULL;
    }
}

bool speech_feed_play(const char *const *texts, int count,
                      speech_feed_done_cb done, void *ctx)
{
    if (!s_queue || count <= 0) return false;
    speech_feed_stop();
    feed_job_t job = { .done = done, .ctx = ctx, .count = count };
    job.texts = heap_caps_calloc(count, sizeof(char *), MALLOC_CAP_SPIRAM);
    if (!job.texts) return false;
    for (int i = 0; i < count; i++) {
        const char *t = texts[i] ? texts[i] : "";
        size_t n = strlen(t) + 1;
        job.texts[i] = heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
        if (!job.texts[i]) {
            for (int j = 0; j < i; j++) heap_caps_free(job.texts[j]);
            heap_caps_free(job.texts);
            return false;
        }
        memcpy(job.texts[i], t, n);
    }
    if (xQueueSend(s_queue, &job, 0) != pdTRUE) {
        for (int i = 0; i < count; i++) heap_caps_free(job.texts[i]);
        heap_caps_free(job.texts);
        return false;
    }
    return true;
}

void speech_feed_stop(void)
{
    s_stop = true;
}

bool speech_feed_active(void)
{
    return s_active;
}
