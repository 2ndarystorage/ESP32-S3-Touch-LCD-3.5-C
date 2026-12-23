#pragma once
#include <stdbool.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>

/* Nemo styles start above 10000; retain the full nonnegative int range. */
static inline bool voicevox_speaker_parse(const char *text, int *out)
{
    if (!text || !*text) return false;
    char *end;
    errno = 0;
    long value = strtol(text, &end, 10);
    if (errno || end == text || *end || value < 0 || value > INT_MAX) return false;
    *out = (int)value;
    return true;
}
