#include "epaper_clock.h"
#include <stdio.h>
#include <time.h>

void epaper_clock_text_at(int64_t utc_seconds, char *out, size_t cap)
{
    if (!out || !cap) return;
    if (utc_seconds < 1704067200LL) {
        snprintf(out, cap, "--/--(-) --:--:--");
        return;
    }
    time_t jst = (time_t)(utc_seconds + 9 * 3600);
    struct tm local;
    if (!gmtime_r(&jst, &local)) { snprintf(out, cap, "--/--(-) --:--:--");return; }
    static const char *weekdays[] = {"日", "月", "火", "水", "木", "金", "土"};
    snprintf(out, cap, "%02d/%02d(%s) %02d:%02d:%02d", local.tm_mon + 1,
             local.tm_mday, weekdays[local.tm_wday], local.tm_hour, local.tm_min, local.tm_sec);
}
void epaper_clock_text(char *out, size_t cap)
{
    epaper_clock_text_at((int64_t)time(NULL), out, cap);
}

#ifdef ESP_PLATFORM
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#if CONFIG_MUSE_BOARD_WAVESHARE_S3_LCD_35
#include "waveshare_clock.h"
#endif

static const char *TAG = "epaper_clock";
static bool s_started;
static void on_time_sync(struct timeval *tv)
{
    char text[40];epaper_clock_text_at(tv->tv_sec, text, sizeof(text));
    ESP_LOGI(TAG, "synchronized JST %s", text);
#if CONFIG_MUSE_BOARD_WAVESHARE_S3_LCD_35
    esp_err_t err = waveshare_clock_set(tv->tv_sec);
    if (err != ESP_OK) ESP_LOGW(TAG, "RTC save after SNTP: %s", esp_err_to_name(err));
#endif
}
static void on_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;(void)base;(void)id;(void)data;
    esp_err_t err = esp_netif_sntp_start();
    if (err != ESP_OK) ESP_LOGW(TAG, "SNTP start failed: %s", esp_err_to_name(err));
}
void epaper_clock_start(void)
{
    if (s_started) return;
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    cfg.start = false;
    cfg.wait_for_sync = false;
    cfg.sync_cb = on_time_sync;
    esp_err_t err = esp_netif_sntp_init(&cfg);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "SNTP initialization failed: %s", esp_err_to_name(err));return;
    }
    err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip, NULL);
    if (err != ESP_OK) { ESP_LOGW(TAG, "SNTP IP handler failed: %s", esp_err_to_name(err));return; }
    s_started = true;
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip = {0};
    if (netif && esp_netif_get_ip_info(netif, &ip) == ESP_OK && ip.ip.addr)
        on_ip(NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, NULL);
    ESP_LOGI(TAG, "JST clock enabled; waiting for network time");
}
#else
void epaper_clock_start(void) {}
#endif
