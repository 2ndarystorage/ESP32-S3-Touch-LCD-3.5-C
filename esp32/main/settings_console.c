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
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "config_store.h"
#include "identity.h"
#include "wifi_known.h"
#include "wifi_mgr.h"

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

    wifi_known_list_t list;
    int n = wifi_known_load(&list);
    cJSON *saved = cJSON_AddArrayToObject(root, "wifi_saved");
    if (saved) {
        for (int i = 0; i < n; i++) {
            cJSON_AddItemToArray(saved,
                                 cJSON_CreateString(list.nets[i].ssid));
        }
    }
    wifi_known_wipe(&list);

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
