#pragma once
#include <stdint.h>
/* Counts timer entries and exposes the age of the latest display heartbeat. */
uint32_t muse_ui_frame_count(void);

uint32_t muse_ui_frame_age_ms(void);
