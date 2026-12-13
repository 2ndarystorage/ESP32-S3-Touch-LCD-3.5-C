#pragma once
#include <stdbool.h>
#include <stdint.h>

static inline int pcf_bcd(uint8_t value)
{
    return (value & 15) > 9 || (value >> 4) > 9 ? -1 : (value >> 4) * 10 + (value & 15);
}

/* Seven registers from 0x04, in 24-hour UTC mode. Reject oscillator-stop
 * and malformed calendar data rather than showing a plausible wrong date. */
static inline bool pcf85063_decode(const uint8_t r[7], int64_t *epoch)
{
    if (r[0] & 0x80) return false;
    int sec = pcf_bcd(r[0] & 0x7f), min = pcf_bcd(r[1] & 0x7f);
    int hour = pcf_bcd(r[2] & 0x3f), day = pcf_bcd(r[3] & 0x3f);
    int month = pcf_bcd(r[5] & 0x1f), year = pcf_bcd(r[6]);
    if (sec < 0 || sec > 59 || min < 0 || min > 59 || hour < 0 || hour > 23 ||
        day < 1 || month < 1 || month > 12 || year < 0) return false;
    year += 2000;
    static const int lengths[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    int max_day = lengths[month - 1] + (month == 2 && year % 4 == 0);
    if (day > max_day) return false;
    int days = 10957; /* 1970-01-01 -> 2000-01-01 */
    for (int y = 2000; y < year; y++) days += 365 + (y % 4 == 0);
    for (int m = 1; m < month; m++) days += lengths[m - 1] + (m == 2 && year % 4 == 0);
    *epoch = ((int64_t)(days + day - 1) * 24 + hour) * 3600 + min * 60 + sec;
    return true;
}
