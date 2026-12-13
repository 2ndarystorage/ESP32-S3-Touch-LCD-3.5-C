#include "waveshare_clock.h"
#include "pcf85063_calendar.h"
#include <time.h>
#include <sys/time.h>
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

extern i2c_master_bus_handle_t board_waveshare_s3_lcd_35_i2c_bus(void);
static i2c_master_dev_handle_t s_rtc;
static SemaphoreHandle_t s_lock;
static const char *TAG = "clock";

static esp_err_t read_reg(uint8_t reg, uint8_t *out, size_t count)
{
    return i2c_master_transmit_receive(s_rtc, &reg, 1, out, count, 100);
}

static esp_err_t write_ctrl(uint8_t value)
{
    uint8_t data[] = {0x00, value};
    return i2c_master_transmit(s_rtc, data, sizeof(data), 100);
}

static int64_t read_epoch(void)
{
    uint8_t ctrl, registers[7];
    int64_t epoch;
    if (read_reg(0, &ctrl, 1) != ESP_OK || (ctrl & 0x22) ||
        read_reg(0x04, registers, sizeof(registers)) != ESP_OK ||
        !pcf85063_decode(registers, &epoch)) return -1;
    return epoch;
}

int64_t waveshare_clock_rtc_epoch(void)
{
    if (!s_rtc || !s_lock) return -1;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    int64_t epoch = read_epoch();
    xSemaphoreGive(s_lock);
    return epoch;
}

static uint8_t bcd(int n) { return (uint8_t)((n / 10) * 16 + n % 10); }

esp_err_t waveshare_clock_set(int64_t utc_seconds)
{
    if (!s_rtc || !s_lock) return ESP_ERR_INVALID_STATE;
    if (utc_seconds < 1735689600LL || utc_seconds > 4102444799LL) return ESP_ERR_INVALID_ARG;
    time_t utc = (time_t)utc_seconds;
    struct tm tm;
    if (!gmtime_r(&utc, &tm)) return ESP_ERR_INVALID_ARG;
    uint8_t data[] = {0x04, bcd(tm.tm_sec), bcd(tm.tm_min), bcd(tm.tm_hour),
        bcd(tm.tm_mday), (uint8_t)tm.tm_wday, bcd(tm.tm_mon + 1), bcd(tm.tm_year - 100)};
    xSemaphoreTake(s_lock, portMAX_DELAY);
    uint8_t ctrl = 0;
    esp_err_t err = read_reg(0, &ctrl, 1);
    bool stopped = false;
    if (err == ESP_OK) {
        err = write_ctrl((ctrl & ~0x02) | 0x20); /* 24h, stop while setting */
        stopped = err == ESP_OK;
    }
    if (err == ESP_OK) err = i2c_master_transmit(s_rtc, data, sizeof(data), 100);
    if (stopped) {
        esp_err_t resume = write_ctrl(ctrl & ~0x22);
        if (err == ESP_OK) err = resume;
    }
    xSemaphoreGive(s_lock);
    if (err == ESP_OK) {
        struct timeval tv = {.tv_sec = (time_t)utc_seconds};
        if (settimeofday(&tv, NULL) != 0) return ESP_FAIL;
        ESP_LOGI(TAG, "UTC set and saved to RTC: %lld", (long long)utc_seconds);
    }
    return err;
}

void waveshare_clock_start(void)
{
    if (s_rtc) return;
    i2c_master_bus_handle_t bus = board_waveshare_s3_lcd_35_i2c_bus();
    if (!bus) return;
    if (!s_lock) s_lock = xSemaphoreCreateMutex();
    if (!s_lock) return;
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = 0x51, .scl_speed_hz = 400000,
    };
    esp_err_t err = i2c_master_bus_add_device(bus, &config, &s_rtc);
    if (err != ESP_OK) { s_rtc = NULL; ESP_LOGW(TAG, "RTC unavailable: %s", esp_err_to_name(err)); return; }
    if (time(NULL) >= 1735689600LL) {
        waveshare_clock_set((int64_t)time(NULL));
        return;
    }
    int64_t utc = waveshare_clock_rtc_epoch();
    if (utc >= 1735689600LL) {
        struct timeval tv = {.tv_sec = (time_t)utc};
        settimeofday(&tv, NULL);
        ESP_LOGI(TAG, "restored UTC from RTC: %lld", (long long)utc);
    } else ESP_LOGI(TAG, "RTC needs time sync via USB or Wi-Fi");
}
