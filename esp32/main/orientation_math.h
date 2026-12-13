#pragma once

#include <stdlib.h>
#include "orientation.h"

/* Panel-frame gravity, in milli-g. Ignore flat, diagonal and low-g holds.
 * Both sides use the same scale: 120/100 is 1.2, not 120/10 (12). */
static inline orient_t orientation_classify(int gx, int gy, int gz, orient_t current)
{
    int ax = abs(gx), ay = abs(gy), az = abs(gz);
    if ((ax < 500 && ay < 500) || (az > ax && az > ay)) return current;
    if (ay * 100 >= ax * 120)
        return gy > 0 ? ORIENT_LANDSCAPE : ORIENT_UPSIDE_DOWN;
    if (ax * 100 >= ay * 120)
        return gx > 0 ? ORIENT_PORTRAIT_A : ORIENT_PORTRAIT_B;
    return current;
}

/* Board mounting verified on hardware: an upright landscape hold reads
 * about (0, -974, -87) mg and must render at 0 degrees. Sensor +Y points
 * toward the panel bottom, so negate both in-plane specific-force axes. */
static inline orient_t orientation_classify_sensor(int x, int y, int z, orient_t current)
{
    return orientation_classify(-x, -y, z, current);
}

static inline int orientation_rotation(orient_t orientation)
{
    return orientation == ORIENT_UPSIDE_DOWN ? 180
         : orientation == ORIENT_PORTRAIT_A ? 270
         : orientation == ORIENT_PORTRAIT_B ? 90 : 0;
}
