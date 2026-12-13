#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

/* UTC internally, JST only for display. Works without changing global TZ. */
static inline bool muse_clock_format(int64_t utc, char *out, size_t cap)
{
    if (!out || !cap) return false;
    time_t jst = (time_t)(utc + 9 * 3600);
    struct tm tm;
    if (utc < 1735689600LL || !gmtime_r(&jst, &tm)) {
        snprintf(out, cap, "--月--日(-) --:--");
        return false;
    }
    static const char *const days[] = {"日", "月", "火", "水", "木", "金", "土"};
    snprintf(out, cap, "%d月%d日(%s) %02d:%02d", tm.tm_mon + 1, tm.tm_mday,
             days[tm.tm_wday], tm.tm_hour, tm.tm_min);
    return true;
}
