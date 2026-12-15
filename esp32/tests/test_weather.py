"""Exercise the weather worker's real HTTP failure paths without hardware."""
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class WeatherTests(unittest.TestCase):
    def test_offline_allocation_http_and_json_failures_preserve_cache(self):
        cjson = ROOT / 'managed_components/espressif__cjson/cJSON'
        with tempfile.TemporaryDirectory() as directory:
            folder = Path(directory)
            # Copy so quoted platform includes resolve to the fakes, rather
            # than pulling the real Wi-Fi/FreeRTOS dependency tree into cc.
            (folder / 'weather.c').write_text((ROOT / 'main/weather.c').read_text())
            (folder / 'weather.h').write_text((ROOT / 'main/weather.h').read_text())
            for name in ('esp_crt_bundle.h', 'esp_http_client.h', 'esp_heap_caps.h',
                         'esp_log.h', 'esp_timer.h', 'freertos/FreeRTOS.h',
                         'freertos/task.h', 'stack_monitor.h', 'wifi_mgr.h'):
                path = folder / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text('')
            harness = folder / 'test.c'
            harness.write_text(r'''
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#define CONFIG_HOMEHUB_WEATHER_LAT "35.0"
#define CONFIG_HOMEHUB_WEATHER_LON "139.0"
#define MALLOC_CAP_SPIRAM 1
#define MALLOC_CAP_8BIT 2
#define ESP_OK 0
#define HTTP_METHOD_GET 0
#define pdTRUE 1
#define pdPASS 1
#define pdMS_TO_TICKS(n) (n)
#define ESP_LOGI(...) ((void)0)
#define ESP_LOGW(...) ((void)0)
#define ESP_LOGE(...) ((void)0)
typedef void *TaskHandle_t;
typedef void *esp_http_client_handle_t;
typedef struct {const char *url; int method, timeout_ms; void *crt_bundle_attach; int buffer_size;} esp_http_client_config_t;
static void *esp_crt_bundle_attach;
static bool connected, alloc_fail, init_fail, read_fail;
static int opened, headers, status, requests, live_buffers, cleanups, tasks;
static size_t pos;
static const char *body;
static bool wifi_mgr_is_connected(void) {return connected;}
static int64_t esp_timer_get_time(void) {return 123456789;}
static void *heap_caps_malloc(size_t bytes, int caps) {
    assert(bytes == 4096 && caps == (MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    if (alloc_fail) return NULL;
    ++live_buffers; return malloc(bytes);
}
static void tracked_free(void *p) {if(p) --live_buffers; free(p);}
static esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *cfg) {
    assert(strstr(cfg->url,"https://api.open-meteo.com/")); ++requests;
    return init_fail ? NULL : (void*)1;
}
static int esp_http_client_open(void *h, int n) {(void)h;(void)n;return opened;}
static int esp_http_client_fetch_headers(void *h) {(void)h;return headers;}
static int esp_http_client_read(void *h, char *out, int cap) {
    (void)h; size_t left=strlen(body)-pos;
    if (!left) return read_fail ? -1 : 0;
    size_t count=left<(size_t)cap ? left : (size_t)cap;
    if (count>37) count=37;
    memcpy(out,body+pos,count);pos+=count;return (int)count;
}
static int esp_http_client_get_status_code(void *h) {(void)h;return status;}
static void esp_http_client_cleanup(void *h) {(void)h;++cleanups;}
static uint32_t ulTaskNotifyTake(int clear, uint32_t ticks) {(void)clear;(void)ticks;return 0;}
static void stack_monitor_record(void *state) {(void)state;}
static int xTaskCreateWithCaps(void (*fn)(void*),const char *name,int bytes,void *arg,int priority,TaskHandle_t *task,int caps) {
    (void)fn;(void)arg;(void)priority;
    assert(!strcmp(name,"weather") && bytes>=12288 && caps==(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    ++tasks;*task=(void*)1;return pdPASS;
}
static void xTaskNotifyGive(void *task) {assert(task);}
#define free tracked_free
#include "weather.c"
#undef free
static void reset(void) {
    assert(live_buffers==0);connected=true;alloc_fail=init_fail=read_fail=false;
    opened=0;headers=1;status=200;requests=cleanups=0;pos=0;
    body="{\"current\":{\"temperature_2m\":18.4,\"weather_code\":0},\"daily\":{\"weather_code\":[0,3],\"temperature_2m_max\":[22,20],\"temperature_2m_min\":[10,9]}}";
}
int main(void) {
    reset();connected=false;assert(!fetch_once() && requests==0 && live_buffers==0);
    reset();alloc_fail=true;assert(!fetch_once() && requests==0 && live_buffers==0);
    reset();init_fail=true;assert(!fetch_once() && requests==1 && live_buffers==0);
    reset();opened=-1;assert(!fetch_once() && cleanups==1 && live_buffers==0);
    reset();headers=-1;assert(!fetch_once() && cleanups==1 && live_buffers==0);
    reset();status=503;assert(!fetch_once() && live_buffers==0);
    reset();assert(fetch_once() && live_buffers==0 && weather_generation()==1);
    char line[128];assert(weather_line(line,sizeof(line)) && strstr(line,"18C"));
    reset();read_fail=true;assert(!fetch_once() && live_buffers==0 && weather_generation()==1);
    reset();body="{broken";assert(!fetch_once() && live_buffers==0 && weather_generation()==1);
    reset();body="{}";assert(!fetch_once() && live_buffers==0 && weather_generation()==1);
    reset();char large[5000];memset(large,'x',sizeof(large)-1);large[sizeof(large)-1]=0;body=large;
    assert(!fetch_once() && live_buffers==0 && weather_generation()==1);
    weather_start();weather_start();assert(tasks==1);weather_request();
    puts("PASS: offline skip, heap cleanup, HTTP failures, cache preservation, PSRAM worker");
}
''')
            binary = folder / 'weather-test'
            subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                            '-Wno-unused-variable', '-I', str(folder), '-I', str(cjson),
                            str(harness), str(cjson / 'cJSON.c'), '-lm', '-o', str(binary)], check=True)
            subprocess.run([str(binary)], check=True)


if __name__ == '__main__':
    unittest.main()
