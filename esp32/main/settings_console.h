#pragma once

#include <stdbool.h>

/*
 * Extra '>' console commands for the USB settings tool (an HTML
 * page driving this console over Web Serial):
 *
 *   settings_status          -> one "@settings {json}" line:
 *                               firmware version, whether an SDK
 *                               token is stored (never its value),
 *                               Wi-Fi state (connected SSID / IP /
 *                               RSSI, joining SSID, saved SSIDs —
 *                               never passwords) and the VOICEVOX
 *                               settings (URL is not a secret).
 *   wifi_set=<ssid>\t<pass>  -> remember a Wi-Fi network (the same
 *                               store the Muse app provisioning
 *                               uses). Applies on the next reconnect
 *                               or reboot; see settings_reboot.
 *   wifi_forget=<ssid>       -> forget one saved network.
 *   clock_set=<UTC seconds>  -> set system clock and onboard RTC (Waveshare 3.5).
 *   settings_reboot          -> restart so saved settings apply.
 *
 * Returns true when the line was one of these commands.
 */
bool settings_console_command(const char *line);
