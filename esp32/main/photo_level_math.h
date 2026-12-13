#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <math.h>

static inline float photo_level_wrap(float degrees)
{
    while (degrees >= 180.f) degrees -= 360.f;
    while (degrees < -180.f) degrees += 360.f;
    return degrees;
}
/* QMI8658 mounting: normal landscape gravity is (0,-1000,0) mg.
 * The projected gravity angle is unreliable near a flat screen or during shocks. */
static inline bool photo_level_gravity(int x, int y, int z, float *degrees)
{
    float plane = (float)x*x + (float)y*y;
    float total = plane + (float)z*z;
    if (plane < 350.f*350.f || total < 650.f*650.f || total > 1350.f*1350.f) return false;
    *degrees = atan2f((float)x, (float)-y) * (180.f / 3.14159265358979323846f);
    return true;
}
static inline float photo_level_filter(float previous, float measured)
{
    return photo_level_wrap(previous + .3f * photo_level_wrap(measured - previous));
}
/* Fit the rotated canvas inside the destination: no content is cropped.
 * Fixed point inner loop copies opaque RGB565 words without changing byte order. */
static inline void photo_level_rotate(const uint16_t *source, uint16_t *dest, int w, int h, float degrees)
{
    float r = degrees * (3.14159265358979323846f / 180.f);
    float c = cosf(r), s = sinf(r);
    float bounds_w = fabsf(c)*w + fabsf(s)*h;
    float bounds_h = fabsf(s)*w + fabsf(c)*h;
    float scale = fminf(1.f, fminf(w / bounds_w, h / bounds_h));
    int32_t cq = lroundf(c * 65536.f / scale), sq = lroundf(s * 65536.f / scale);
    int32_t cx = (w-1)*32768, cy = (h-1)*32768;
    for (int y=0; y<h; ++y) {
        int32_t xq = cx - (int64_t)cq*(w-1)/2 + (int64_t)sq*(2*y-h+1)/2;
        int32_t yq = cy + (int64_t)sq*(w-1)/2 + (int64_t)cq*(2*y-h+1)/2;
        for (int x=0; x<w; ++x, xq+=cq, yq-=sq) {
            int sx=(xq+32768)>>16, sy=(yq+32768)>>16;
            dest[y*w+x] = sx>=0 && sx<w && sy>=0 && sy<h ? source[sy*w+sx] : 0;
        }
    }
}
