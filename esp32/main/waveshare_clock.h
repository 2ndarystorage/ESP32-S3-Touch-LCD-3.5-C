#pragma once
#include <stdint.h>
#include "esp_err.h"

void waveshare_clock_start(void);
esp_err_t waveshare_clock_set(int64_t utc_seconds);
int64_t waveshare_clock_rtc_epoch(void);
