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
 * Weather fetch. See weather.h for the shape of it.
 *
 * Open-Meteo needs no key and answers a small JSON document: the
 * current temperature and WMO weather code, plus two days of daily
 * code/high/low. A dedicated low-priority task owns the data; it
 * fetches when asked (weather_request, from the photo frame's entry)
 * and again whenever the cached data is over 30 minutes old, checked
 * on a 5-minute wake. Failures simply keep the old data (or none, in
 * which case the frame draws no weather line).
 */

#include "weather.h"

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "stack_monitor.h"
#include "wifi_mgr.h"

static const char *TAG = "weather";

#define WEATHER_URL_FMT \
    "https://api.open-meteo.com/v1/forecast?latitude=%s&longitude=%s" \
    "&current=temperature_2m,weather_code" \
    "&daily=weather_code,temperature_2m_max,temperature_2m_min" \
    "&forecast_days=2&timezone=Asia%%2FTokyo"
#define WEATHER_STALE_US (30LL * 60 * 1000 * 1000)
#define WEATHER_WAKE_MS (5 * 60 * 1000)
#define WEATHER_RESPONSE_BYTES 4096
#define WEATHER_STACK_BYTES (12 * 1024)

typedef struct {
    bool ok;
    int cur_temp;       /* rounded degrees C */
    int cur_code;       /* WMO weather code */
    int today_code, today_hi, today_lo;
    int tmr_code, tmr_hi, tmr_lo;
    int64_t fetched_us;
    int generation;
} weather_data_t;

static weather_data_t s_data;
static TaskHandle_t s_task;

/* WMO weather codes -> short ASCII labels for the pixel font. */
static const char *code_label(int code)
{
    switch (code) {
    case 0: return "Clear";
    case 1: return "M.Clear";
    case 2: return "P.Cloudy";
    case 3: return "Cloudy";
    case 45: case 48: return "Fog";
    case 51: case 53: case 55: case 56: case 57: return "Drizzle";
    case 61: return "Rain-";
    case 63: return "Rain";
    case 65: return "Rain+";
    case 66: case 67: return "FrzRain";
    case 71: case 73: case 75: case 77: return "Snow";
    case 80: case 81: case 82: return "Showers";
    case 85: case 86: return "SnowShr";
    case 95: return "Thunder";
    case 96: case 99: return "ThndrHail";
    default: return "---";
    }
}

static int json_int_at(const cJSON *arr, int idx)
{
    const cJSON *v = cJSON_GetArrayItem(arr, idx);
    return cJSON_IsNumber(v) ? (int)lrint(v->valuedouble) : 0;
}

static bool fetch_once(void)
{
    /* A missing network is routine at first boot, not an HTTP/TLS request. */
    if (!wifi_mgr_is_connected()) {
        ESP_LOGI(TAG, "refresh skipped: Wi-Fi offline");
        return false;
    }
    char url[320];
    snprintf(url, sizeof(url), WEATHER_URL_FMT,
             CONFIG_HOMEHUB_WEATHER_LAT, CONFIG_HOMEHUB_WEATHER_LON);
    /* Keep the response off the TLS worker's stack. The old 4 KB local
     * array left only ~2 KB for HTTP/TLS and its failure logging. */
    char *buf = heap_caps_malloc(WEATHER_RESPONSE_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return false;
    size_t have = 0;
    bool ok = false;

    esp_http_client_config_t cfg = {
        .url = url,
        .method = HTTP_METHOD_GET,
        .timeout_ms = 15000,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .buffer_size = 2048,
    };
    esp_http_client_handle_t http = esp_http_client_init(&cfg);
    if (!http) { free(buf); return false; }
    if (esp_http_client_open(http, 0) == ESP_OK &&
        esp_http_client_fetch_headers(http) >= 0) {
        int n = 0;
        while (have < WEATHER_RESPONSE_BYTES - 1 &&
               (n = esp_http_client_read(http, buf + have,
                                         WEATHER_RESPONSE_BYTES - 1 - have)) > 0) {
            have += (size_t)n;
        }
        ok = esp_http_client_get_status_code(http) == 200 && have > 0 && n == 0;
    }
    esp_http_client_cleanup(http);
    if (!ok) {
        ESP_LOGW(TAG, "fetch failed");
        free(buf);
        return false;
    }
    buf[have] = '\0';

    cJSON *root = cJSON_ParseWithOpts(buf, NULL, true);
    free(buf);
    if (!root) return false;
    const cJSON *cur = cJSON_GetObjectItemCaseSensitive(root, "current");
    const cJSON *daily = cJSON_GetObjectItemCaseSensitive(root, "daily");
    const cJSON *temp = cJSON_GetObjectItemCaseSensitive(cur, "temperature_2m");
    const cJSON *ccode = cJSON_GetObjectItemCaseSensitive(cur, "weather_code");
    const cJSON *dcodes = cJSON_GetObjectItemCaseSensitive(daily, "weather_code");
    const cJSON *dmax = cJSON_GetObjectItemCaseSensitive(daily, "temperature_2m_max");
    const cJSON *dmin = cJSON_GetObjectItemCaseSensitive(daily, "temperature_2m_min");
    if (cJSON_IsNumber(temp) && cJSON_IsNumber(ccode) &&
        cJSON_IsArray(dcodes) && cJSON_IsArray(dmax) && cJSON_IsArray(dmin) &&
        cJSON_GetArraySize(dcodes) >= 2) {
        s_data.cur_temp = (int)lrint(temp->valuedouble);
        s_data.cur_code = (int)ccode->valuedouble;
        s_data.today_code = json_int_at(dcodes, 0);
        s_data.today_hi = json_int_at(dmax, 0);
        s_data.today_lo = json_int_at(dmin, 0);
        s_data.tmr_code = json_int_at(dcodes, 1);
        s_data.tmr_hi = json_int_at(dmax, 1);
        s_data.tmr_lo = json_int_at(dmin, 1);
        s_data.fetched_us = esp_timer_get_time();
        s_data.ok = true;
        s_data.generation++;
        ESP_LOGI(TAG, "%s %dC H%d L%d", code_label(s_data.cur_code),
                 s_data.cur_temp, s_data.today_hi, s_data.today_lo);
    } else {
        ESP_LOGW(TAG, "unexpected JSON shape");
        ok = false;
    }
    cJSON_Delete(root);
    return ok;
}

static void weather_task(void *arg)
{
    (void)arg;
    while (true) {
        uint32_t n = ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(WEATHER_WAKE_MS));
        bool stale = !s_data.ok ||
                     esp_timer_get_time() - s_data.fetched_us > WEATHER_STALE_US;
        if ((n > 0 || stale) && stale) {
            fetch_once();
            stack_monitor_record(NULL);
        }
    }
}

void weather_start(void)
{
    if (s_task) return;
    if (xTaskCreateWithCaps(weather_task, "weather", WEATHER_STACK_BYTES, NULL, 3,
                            &s_task, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
        s_task = NULL;
    }
}

void weather_request(void)
{
    if (s_task) xTaskNotifyGive(s_task);
}

int weather_generation(void)
{
    return s_data.generation;
}

bool weather_line(char *out, size_t cap)
{
    if (!s_data.ok) return false;
    snprintf(out, cap, "%s %dC H%d L%d  Tmr %s H%d L%d",
             code_label(s_data.cur_code), s_data.cur_temp,
             s_data.today_hi, s_data.today_lo,
             code_label(s_data.tmr_code), s_data.tmr_hi, s_data.tmr_lo);
    if (strlen(out) > 38) {
        /* The clock band fits ~38 scale-2 characters; drop tomorrow
         * rather than clip both ends of a centred line. */
        snprintf(out, cap, "%s %dC H%d L%d",
                 code_label(s_data.cur_code), s_data.cur_temp,
                 s_data.today_hi, s_data.today_lo);
    }
    return true;
}
