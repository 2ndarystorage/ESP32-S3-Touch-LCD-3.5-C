/*
 * Settings console commands for the USB settings tool. See
 * settings_console.h for the command list. Status output never
 * includes the SDK token value or Wi-Fi passwords.
 */

#include "settings_console.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#if CONFIG_MUSE_BOARD_WAVESHARE_S3_LCD_35
#include "muse_voice.h"
#include "muse_chat.h"
#include "muse_settings.h"
#include "muse_clock_format.h"
#include "muse_state.h"
#include "muse_ui_health.h"
#include "waveshare_clock.h"
#include "waveshare_ota.h"
#include "waveshare_camera.h"
#include "sd_gallery.h"
extern bool muse_orient_debug(int *, int *, int *, int *);
#endif
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "config_store.h"
#include "identity.h"
#include "wifi_known.h"
#include "wifi_mgr.h"
#if CONFIG_HOMEHUB_NEWS_VIEW
#include "news_view.h"
#endif

static const char *TAG = "settings_console";

static void print_status(void)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        printf("@settings error memory\n");
        fflush(stdout);
        return;
    }
    const esp_app_desc_t *app = esp_app_get_description();
    cJSON_AddStringToObject(root, "version", app ? app->version : "?");
    cJSON_AddNumberToObject(root, "internal_free", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(root, "dma_largest", heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA));
#if CONFIG_MUSE_BOARD_WAVESHARE_S3_LCD_35
    cJSON_AddNumberToObject(root, "uptime_s", (double)(esp_timer_get_time() / 1000000));
    cJSON_AddNumberToObject(root, "reset_reason", esp_reset_reason());
    cJSON_AddNumberToObject(root, "wakeup_cause", esp_sleep_get_wakeup_cause());
    cJSON_AddNumberToObject(root, "internal_min", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddBoolToObject(root, "asleep", muse_state_asleep());
    cJSON_AddBoolToObject(root, "on_battery", muse_state_on_battery());
    muse_power_t power = muse_state_power();
    cJSON_AddBoolToObject(root, "usb_power", power.usb);
    cJSON_AddBoolToObject(root, "charging", power.charging);
    cJSON_AddNumberToObject(root, "ui_frames", muse_ui_frame_count());
    cJSON_AddNumberToObject(root, "ui_frame_age_ms", muse_ui_frame_age_ms());
    muse_hatch_status_t chat;
    muse_hatch_status(&chat);
    cJSON_AddStringToObject(root, "chat_state", muse_hatch_state_name(chat.state));
    cJSON_AddStringToObject(root, "chat_detail", chat.detail);
    cJSON_AddBoolToObject(root, "chat_ready", muse_hatch_ready());
    cJSON_AddBoolToObject(root, "voice_notes", muse_settings_voice_notes());
#if CONFIG_MUSE_REALTIME_VOICE
    cJSON_AddBoolToObject(root, "realtime_voice", true);
#else
    cJSON_AddBoolToObject(root, "realtime_voice", false);
#endif
    int64_t now = (int64_t)time(NULL);
    char clock_text[48];
    muse_clock_format(now, clock_text, sizeof(clock_text));
    cJSON_AddStringToObject(root, "clock_jst", clock_text);
    cJSON_AddNumberToObject(root, "clock_epoch", (double)now);
    cJSON_AddNumberToObject(root, "rtc_epoch", (double)waveshare_clock_rtc_epoch());
    cJSON_AddNumberToObject(root, "volume", muse_settings_volume());
    cJSON_AddBoolToObject(root, "speaker_on", muse_settings_speaker_on());
    int x, y, z, degrees;
    if (muse_orient_debug(&x, &y, &z, &degrees)) {
        cJSON *imu = cJSON_AddObjectToObject(root, "orientation");
        if (imu) {
            cJSON_AddNumberToObject(imu, "x_mg", x);
            cJSON_AddNumberToObject(imu, "y_mg", y);
            cJSON_AddNumberToObject(imu, "z_mg", z);
            cJSON_AddNumberToObject(imu, "degrees", degrees);
        }
    }
#endif
    const char *tok = identity_sdk_token();
    cJSON_AddBoolToObject(root, "sdk_token", tok && tok[0]);

    bool connected = wifi_mgr_is_connected();
    cJSON_AddBoolToObject(root, "wifi_connected", connected);
    if (connected) {
        wifi_ap_record_t ap = {0};
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            cJSON_AddStringToObject(root, "wifi_ssid",
                                    (const char *)ap.ssid);
            cJSON_AddNumberToObject(root, "wifi_rssi", ap.rssi);
        }
        esp_netif_t *netif = wifi_mgr_get_netif();
        esp_netif_ip_info_t ip = {0};
        if (netif && esp_netif_get_ip_info(netif, &ip) == ESP_OK
            && ip.ip.addr != 0) {
            char buf[16];
            snprintf(buf, sizeof(buf), IPSTR, IP2STR(&ip.ip));
            cJSON_AddStringToObject(root, "wifi_ip", buf);
        }
    } else {
        char joining[WIFI_KNOWN_SSID_MAX + 1];
        if (wifi_mgr_joining(joining, sizeof(joining)) && joining[0]) {
            cJSON_AddStringToObject(root, "wifi_joining", joining);
        }
    }

    /* Eight AP records include proxy credentials and exceed the serial
     * task's old 3.5 KB stack. Keep them on the heap and wipe after use. */
    wifi_known_list_t *list = malloc(sizeof(*list));
    if (!list) {
        cJSON_Delete(root);
        printf("@settings error memory\n");
        fflush(stdout);
        return;
    }
    int n = wifi_known_load(list);
    cJSON *saved = cJSON_AddArrayToObject(root, "wifi_saved");
    if (saved) {
        for (int i = 0; i < n; i++) {
            cJSON_AddItemToArray(saved,
                                 cJSON_CreateString(list->nets[i].ssid));
        }
    }
    wifi_known_wipe(list);
    free(list);

#if CONFIG_HOMEHUB_VOICEVOX
    char vv_url[256];
    if (config_get_str("vv_url", vv_url, sizeof(vv_url)) && vv_url[0]) {
        cJSON_AddStringToObject(root, "vv_url", vv_url);
    }
    char vv_sp[16];
    if (config_get_str("vv_speaker", vv_sp, sizeof(vv_sp)) && vv_sp[0]) {
        cJSON_AddNumberToObject(root, "vv_speaker", atoi(vv_sp));
    }
#endif

    char *text = cJSON_PrintUnformatted(root);
    if (text) {
        printf("@settings %s\n", text);
        cJSON_free(text);
    } else {
        printf("@settings error memory\n");
    }
    cJSON_Delete(root);
    fflush(stdout);
}

bool settings_console_command(const char *line)
{
#if CONFIG_HOMEHUB_NEWS_VIEW
    if (strcmp(line, "news_speak") == 0) {
        printf("@news_speak %s\n", news_view_speak_headlines() ? "queued" : "error busy");
        fflush(stdout);
        return true;
    }
#endif
#if CONFIG_MUSE_BOARD_WAVESHARE_S3_LCD_35
    if (waveshare_ota_console(line)) return true;
#endif
#if CONFIG_HOMEHUB_WAVESHARE_CAMERA
    if (waveshare_camera_console(line)) return true;
    if (sd_gallery_console(line)) return true;
#endif
#if CONFIG_MUSE_BOARD_WAVESHARE_S3_LCD_35
    if (strncmp(line, "clock_set=", 10) == 0) {
        char *end;
        int64_t epoch = strtoll(line + 10, &end, 10);
        esp_err_t err = end == line + 10 || *end ? ESP_ERR_INVALID_ARG : waveshare_clock_set(epoch);
        printf("@clock_set %s\n", err == ESP_OK ? "ok" : esp_err_to_name(err));
        fflush(stdout);
        return true;
    }
    if (strcmp(line, "audio_test") == 0) {
        muse_voice_request_loopback();
        printf("@audio_test queued\n");
        fflush(stdout);
        return true;
    }
#endif
    if (strcmp(line, "settings_status") == 0) {
        print_status();
        return true;
    }
    if (strncmp(line, "wifi_set=", 9) == 0) {
        /* wifi_set=<ssid>\t<password>; the tab separator lets both
         * fields contain spaces. */
        const char *ssid = line + 9;
        const char *tab = strchr(ssid, '\t');
        if (!tab || tab == ssid) {
            printf("@wifi_set error invalid\n");
            fflush(stdout);
            return true;
        }
        size_t ssid_len = (size_t)(tab - ssid);
        const char *pass = tab + 1;
        if (ssid_len > WIFI_KNOWN_SSID_MAX
            || strlen(pass) > WIFI_KNOWN_PASS_MAX) {
            printf("@wifi_set error invalid\n");
            fflush(stdout);
            return true;
        }
        char ssid_buf[WIFI_KNOWN_SSID_MAX + 1];
        memcpy(ssid_buf, ssid, ssid_len);
        ssid_buf[ssid_len] = '\0';
        if (!wifi_known_remember(ssid_buf, pass, -1)) {
            printf("@wifi_set error storage\n");
        } else {
            ESP_LOGI(TAG, "Wi-Fi network remembered: %s", ssid_buf);
            printf("@wifi_set ok\n");
        }
        fflush(stdout);
        return true;
    }
    if (strncmp(line, "wifi_forget=", 12) == 0) {
        const char *ssid = line + 12;
        if (!ssid[0] || strlen(ssid) > WIFI_KNOWN_SSID_MAX) {
            printf("@wifi_forget error invalid\n");
        } else if (!wifi_known_forget(ssid)) {
            printf("@wifi_forget error storage\n");
        } else {
            ESP_LOGI(TAG, "Wi-Fi network forgotten: %s", ssid);
            printf("@wifi_forget ok\n");
        }
        fflush(stdout);
        return true;
    }
    if (strcmp(line, "settings_reboot") == 0) {
        printf("@settings_reboot ok\n");
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(300));
        esp_restart();
        return true;
    }
    return false;
}
