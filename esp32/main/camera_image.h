#pragma once
/* Raw OV5640 top points left in the confirmed normal landscape hold. */
static inline int camera_image_rotation(int display_degrees)
{
    return (90 - display_degrees + 360) % 360;
}
static inline void camera_image_point(int x, int y, int w, int h, int degrees, int *ox, int *oy)
{
    if (degrees == 90) { *ox = h - 1 - y; *oy = x; }
    else if (degrees == 180) { *ox = w - 1 - x; *oy = h - 1 - y; }
    else if (degrees == 270) { *ox = y; *oy = w - 1 - x; }
    else { *ox = x; *oy = y; }
}
