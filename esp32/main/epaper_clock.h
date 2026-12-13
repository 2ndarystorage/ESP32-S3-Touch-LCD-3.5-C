#pragma once
#include <stddef.h>
#include <stdint.h>

// JST display formatting does not change the process-wide timezone.
void epaper_clock_text_at(int64_t utc_seconds, char *out, size_t cap);
void epaper_clock_text(char *out, size_t cap);
// Call after wifi_mgr_init(); starts/reuses SNTP and restarts it on IP gain.
void epaper_clock_start(void);
