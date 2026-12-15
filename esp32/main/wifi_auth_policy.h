#pragma once
#include <stdbool.h>
#include "esp_wifi_types.h"

/* WPA1 is selected only for the explicitly chosen AP whose scan reports it.
 * Unknown and modern secured APs retain the WPA2 minimum. */
static inline wifi_auth_mode_t wifi_auth_threshold(bool has_password,
                                                  wifi_auth_mode_t observed)
{
    if (!has_password) return WIFI_AUTH_OPEN;
    return observed == WIFI_AUTH_WPA_PSK ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_WPA2_PSK;
}
