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

#include "sdk_token_console.h"

#include <stdio.h>
#include <string.h>

#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#include "soc/soc_caps.h"

#include "esp_wifi.h"
#include "identity.h"
#include "config_store.h"
#if CONFIG_HOMEHUB_VOICEVOX
#include "voicevox.h"
#endif
#if CONFIG_HOMEHUB_VOICE_BOARD_XIAO_SENSE
#include "xiao_reader_api.h"
#include "xiao_tts.h"
#include "voice_player.h"
#endif
#if CONFIG_HOMEHUB_EPAPER_I2C_CHAT
#include "epaper_chat.h"
#endif
#include "wifi_known.h"
#include "wifi_mgr.h"
#include "settings_console.h"
#include "network_proxy_tls.h"
#if CONFIG_MUSE_ENABLED
#include "muse_link.h"
#endif

// The chip's own USB port, where it has one and the log goes to it.
#define USJ_CONSOLE (SOC_USB_SERIAL_JTAG_SUPPORTED && \
                     (CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG || CONFIG_ESP_CONSOLE_SECONDARY_USB_SERIAL_JTAG))
#if USJ_CONSOLE
#include "driver/usb_serial_jtag.h"
#include "hal/usb_serial_jtag_ll.h"
#endif

static const char *TAG = "link.sdk_token";

#define COMMAND "sdk_token="
// SDK-token or per-network proxy JSON command, including the leading '>'.
#define COMMAND_LINE_MAX 1024

static bool proxy_command(const char *line) {
    const char *prefix = "wifi_proxy=";
    if (strncmp(line, prefix, strlen(prefix))) return false;
    cJSON *root = cJSON_Parse(line + strlen(prefix));
    cJSON *ssid = cJSON_GetObjectItemCaseSensitive(root, "ssid");
    cJSON *object = cJSON_GetObjectItemCaseSensitive(root, "proxy");
    network_proxy_config_t proxy = {0};
    const char *result = "error invalid";
    if (!cJSON_IsString(ssid) || !ssid->valuestring[0]
        || strlen(ssid->valuestring) > WIFI_KNOWN_SSID_MAX) goto done;
    if (object) {
        if (!network_proxy_parse(object, &proxy)) goto done;
#if CONFIG_MUSE_ENABLED
        result = muse_link_wifi_proxy_set(ssid->valuestring, &proxy) ? "saving" : "error busy_or_unknown_network";
#else
        bool ok = wifi_known_set_proxy(ssid->valuestring, &proxy);
        network_proxy_config_t check;
        ok = ok && wifi_known_get_proxy(ssid->valuestring, &check)
             && network_proxy_equal(&check, &proxy);
        network_proxy_wipe(&check, sizeof(check));
        result = ok ? "saved" : "error storage_or_unknown_network";
        wifi_config_t current;
        if (ok && esp_wifi_get_config(WIFI_IF_STA, &current) == ESP_OK
            && !strncmp((const char *)current.sta.ssid, ssid->valuestring, sizeof(current.sta.ssid))) {
            // The normal reconnect path picks up the stored proxy.
            network_proxy_set_active(&proxy);
        }
#endif
    } else {
#if CONFIG_MUSE_ENABLED
        int state = muse_link_wifi_proxy_get(ssid->valuestring, &proxy);
#else
        int state = wifi_known_get_proxy(ssid->valuestring, &proxy) ? 0 : -1;
#endif
        if (state < 0) { result = state == -2 ? "error storage" : "error unknown_network"; goto done; }
        // Status deliberately excludes user names and passwords.
        cJSON *status = cJSON_CreateObject();
        bool built = status && cJSON_AddStringToObject(status, "ssid", ssid->valuestring)
            && cJSON_AddStringToObject(status, "type", proxy.type == NETWORK_PROXY_OFF ? "off"
                : proxy.type == NETWORK_PROXY_HTTP ? "http" : proxy.type == NETWORK_PROXY_SOCKS5 ? "socks5" : "invalid")
            && cJSON_AddStringToObject(status, "host", proxy.host)
            && cJSON_AddNumberToObject(status, "port", proxy.port)
            && cJSON_AddBoolToObject(status, "authenticated", proxy.username[0] != 0)
            && cJSON_AddBoolToObject(status, "saving", state == 1);
        char *text = built ? cJSON_PrintUnformatted(status) : NULL;
        if (text) printf("@wifi_proxy %s\n", text);
        else printf("@wifi_proxy error memory\n");
        cJSON_free(text);
        cJSON_Delete(status);
        result = NULL;
    }
done:
    network_proxy_wipe(&proxy, sizeof(proxy));
    network_proxy_delete_json(root);
    if (result) printf("@wifi_proxy %s\n", result);
    fflush(stdout);
    return true;
}

#if CONFIG_HOMEHUB_XIAO_SENSE_CAMERA
#include "xiao_sense_camera.h"
#include "freertos/idf_additions.h"
#include "esp_heap_caps.h"
static void xiao_camera_test_task(void *arg) {
    (void)arg;
    char *image = NULL;
    const char *error = NULL;
    if (xiao_sense_camera_capture(&image, &error)) {
        printf("@camera_test begin\n");
        for (size_t i = 0, n = strlen(image); i < n; i += 512) {
            printf("@camera_data %.*s\n", (int)((n-i < 512) ? n-i : 512), image+i);
        }
        printf("@camera_test ok\n");
        free(image);
    } else printf("@camera_test error %s\n", error ? error : "unknown");
    fflush(stdout);
    vTaskDeleteWithCaps(NULL);
}
#endif

#if CONFIG_HOMEHUB_VOICE_BOARD_XIAO_SENSE
extern esp_err_t xiao_speaker_test(void);
extern esp_err_t xiao_wake_chime(void);
static void xiao_speaker_test_task(void *arg) {
    esp_err_t err = arg ? xiao_wake_chime() : xiao_speaker_test();
    printf("@speaker_test %s\n", err == ESP_OK ? "ok" : esp_err_to_name(err));
    fflush(stdout);
    vTaskDeleteWithCaps(NULL);
}
#endif

#if CONFIG_HOMEHUB_VOICE_BOARD_XIAO_SENSE && CONFIG_HOMEHUB_EPAPER_I2C_CHAT
static void epaper_speech_test_task(void *arg) {
    (void)arg;
    static const char text[] =
        "これは電子ペーパーのページ切り替えテストです。長い説明を画面に収まる長さに分け、読み上げている場所に合わせて表示を進めます。"
        "次のページでは、音声の再生位置を確認してから画面を切り替えます。まだ読んでいない文章へ画面だけが先に進まないようにしています。"
        "最後のページです。日本語の文字を途中で切らず、文章の続きが順番に表示されればテストは成功です。読み上げが終わった後も、最後のページを画面に残します。";
    voice_player_begin();
    bool ok = xiao_tts_submit(text);
    unsigned waited = 0;
    while (ok && xiao_tts_pending() && waited < 240000) {
        vTaskDelay(pdMS_TO_TICKS(20)); waited += 20;
    }
    voice_player_end();
    ok = ok && !xiao_tts_pending() && voice_player_wait(30000);
    ok = ok && voice_player_started() && voice_player_played_frames() > 0;
    if (!ok) voice_player_stop();
    xiao_reader_busy(false);
    printf("@epaper_speech_test %s\n", ok ? "done" : "failed");fflush(stdout);
    vTaskDeleteWithCaps(NULL);
}
#endif

#if CONFIG_HOMEHUB_VOICE_BOARD_XIAO_SENSE && CONFIG_MUSE_REALTIME_VOICE
extern bool voice_xiao_test_call(void);
#endif
#if CONFIG_XIAO_WAKEWORD_ENABLE
extern bool xiao_wake_console(const char *line);
#endif
bool sdk_token_console_command(const char *line) {
#if CONFIG_HOMEHUB_VOICE_BOARD_XIAO_SENSE && CONFIG_HOMEHUB_EPAPER_I2C_CHAT
    if (!strcmp(line, "epaper_speech_test")) {
        if (!epaper_chat_is_ready() || !voice_player_ready() || xiao_reader_is_busy()) {
            printf("@epaper_speech_test unavailable\n");
        } else {
            xiao_reader_busy(true);
            if (xTaskCreateWithCaps(epaper_speech_test_task, "epaper_speech_test", 8192, NULL, 4, NULL,
                                   MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
                xiao_reader_busy(false);printf("@epaper_speech_test allocation_failed\n");
            } else printf("@epaper_speech_test started\n");
        }
        fflush(stdout);return true;
    }
#endif
#if CONFIG_HOMEHUB_EPAPER_I2C_CHAT
    if (!strcmp(line, "epaper_test")) {
        if (epaper_chat_is_ready()) {
            epaper_chat_post(true, "文字表示テスト");
            epaper_chat_post(false, "こんにちは。日本語を表示しています。");
            epaper_chat_set_status("読み上げ待ち");
            printf("@epaper_test accepted\n");
        } else printf("@epaper_test not_ready\n");
        fflush(stdout);
        return true;
    }
#endif
#if CONFIG_HOMEHUB_VOICE_BOARD_XIAO_SENSE
    if (xiao_reader_console(line)) return true;
#endif
#if CONFIG_XIAO_WAKEWORD_ENABLE
    if (xiao_wake_console(line)) return true;
#endif
#if CONFIG_HOMEHUB_VOICE_BOARD_XIAO_SENSE
    if (strcmp(line, "google_tts_status") == 0) {
        char key[256] = {0};
        bool configured = config_get_str("google_tts_key", key, sizeof(key)) && key[0];
        network_proxy_wipe(key, sizeof(key));
        printf("@google_tts_status %s\n", configured ? "configured" : "not_configured");
        fflush(stdout);
        return true;
    }
    if (strncmp(line, "google_tts_key=", 15) == 0) {
        const char *key = line + 15;
        if (strlen(key) < 20 || strlen(key) > 200) printf("@google_tts_key error invalid\n");
        else if (!config_set_str("google_tts_key", key)) printf("@google_tts_key error storage\n");
        else { printf("@google_tts_key ok\n"); fflush(stdout); vTaskDelay(pdMS_TO_TICKS(300)); esp_restart(); }
        fflush(stdout);
        return true;
    }
#endif
#if CONFIG_HOMEHUB_VOICE_BOARD_XIAO_SENSE && CONFIG_MUSE_REALTIME_VOICE
    if (strcmp(line, "voice_call_test") == 0) {
        printf("@voice_call_test %s\n", voice_xiao_test_call() ? "started" : "not_ready");
        fflush(stdout);
        return true;
    }
#endif
#if CONFIG_HOMEHUB_VOICE_BOARD_XIAO_SENSE
    if (strcmp(line, "speaker_test") == 0 || strcmp(line, "wake_chime_test") == 0) {
        void *mode = strcmp(line, "wake_chime_test") == 0 ? (void *)1 : NULL;
        if (xTaskCreateWithCaps(xiao_speaker_test_task, "speaker_test", 8192, mode, 4, NULL,
                               MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
            printf("@speaker_test error task allocation\n");
        return true;
    }
#endif
#if CONFIG_HOMEHUB_XIAO_SENSE_CAMERA
    if (strcmp(line, "camera_test") == 0) {
        if (xTaskCreateWithCaps(xiao_camera_test_task, "camera_test", 8192, NULL, 4, NULL,
                                MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS)
            printf("@camera_test error task allocation\n");
        return true;
    }
#endif
    if (proxy_command(line)) return true;
    if (settings_console_command(line)) return true;
#if CONFIG_HOMEHUB_VOICEVOX
    if (voicevox_console_command(line)) return true;
#endif
    if (strncmp(line, COMMAND, strlen(COMMAND)) != 0) return false;
    const char *token = line + strlen(COMMAND);
    if (!identity_sdk_token_valid(token)) {
        ESP_LOGW(TAG, "not an SDK token");
        printf("@sdk_token error invalid\n");
        fflush(stdout);
        return true;
    }
    if (!identity_set_sdk_token(token)) {
        ESP_LOGE(TAG, "couldn't store the SDK token");
        printf("@sdk_token error storage\n");
        fflush(stdout);
        return true;
    }
    ESP_LOGI(TAG, "stored SDK token %.12s, restarting to use it", token);
    printf("@sdk_token ok\n");
    fflush(stdout);
    vTaskDelay(pdMS_TO_TICKS(500));   // let the answer reach the host
    esp_restart();
    return true;
}

// Collects bytes into a line and runs it on '\n' if it starts with '>'.
// Longer lines are dropped.
typedef struct {
    char buf[COMMAND_LINE_MAX];
    size_t len;
    bool overflow;
} line_reader_t;

static void feed(line_reader_t *r, char c) {
    if (c == '\r') return;
    if (c != '\n') {
        if (r->len < sizeof(r->buf) - 1) {
            r->buf[r->len++] = c;
        } else {
            r->overflow = true;
        }
        return;
    }
    r->buf[r->len] = '\0';
    if (!r->overflow && r->buf[0] == '>') sdk_token_console_command(r->buf + 1);
    network_proxy_wipe(r->buf, sizeof(r->buf));
    r->len = 0;
    r->overflow = false;
}

#if CONFIG_ESP_CONSOLE_UART
static void uart_task(void *arg) {
    (void)arg;
    line_reader_t r = {0};
    for (;;) {
        uint8_t c;
        if (uart_read_bytes(CONFIG_ESP_CONSOLE_UART_NUM, &c, 1, portMAX_DELAY) == 1) feed(&r, (char)c);
    }
}
#endif

#if USJ_CONSOLE
static void usj_task(void *arg) {
    (void)arg;
    line_reader_t r = {0};
    for (;;) {
        uint8_t c;
        if (usb_serial_jtag_read_bytes(&c, 1, portMAX_DELAY) == 1) feed(&r, (char)c);
    }
}
#endif

void sdk_token_console_start(void) {
#if CONFIG_ESP_CONSOLE_UART
    // With the driver installed, the log goes through it too, so it can't
    // interleave with what the driver sends.
    if (uart_driver_install(CONFIG_ESP_CONSOLE_UART_NUM, COMMAND_LINE_MAX, 0, 0, NULL, 0) == ESP_OK) {
        uart_vfs_dev_use_driver(CONFIG_ESP_CONSOLE_UART_NUM);
        xTaskCreate(uart_task, "sdk_token_uart", 4096, NULL, 3, NULL);
    } else {
        ESP_LOGW(TAG, "no console UART; can't set the SDK token over it");
    }
#endif
#if USJ_CONSOLE
    // Firmware flashed before this one can leave the port's interrupts on,
    // and they outlast a reset: M5Stack's CoreMatrix factory firmware leaves
    // the 1 ms start-of-frame one on, which the driver doesn't handle, so its
    // handler would run without end and stop the boot. The driver turns on
    // the ones it uses.
    usb_serial_jtag_ll_disable_intr_mask(USB_SERIAL_JTAG_LL_INTR_MASK);
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    cfg.rx_buffer_size = COMMAND_LINE_MAX;
    if (usb_serial_jtag_driver_install(&cfg) == ESP_OK) {
        xTaskCreate(usj_task, "sdk_token_usj", 4096, NULL, 3, NULL);
    } else {
        ESP_LOGW(TAG, "no USB Serial/JTAG driver; can't set the SDK token over it");
    }
#endif
}
