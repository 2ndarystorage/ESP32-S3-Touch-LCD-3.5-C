#pragma once
#include <stdbool.h>
/* Dedicated local OTA; the SDK's generic OTA remains disabled. */
void waveshare_ota_start(void);
void waveshare_ota_ui_ready(void);
bool waveshare_ota_boot_healthy(void);
bool waveshare_ota_confirm_running(void);
bool waveshare_ota_busy(void);
bool waveshare_ota_console(const char *line);
