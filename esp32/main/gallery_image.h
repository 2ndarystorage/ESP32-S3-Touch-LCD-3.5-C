#pragma once
#include <stdbool.h>
/* Square/unknown dimensions match neither upright display class. */
static inline bool gallery_image_matches(unsigned width, unsigned height, bool portrait)
{
    return width && height && (portrait ? height > width : width > height);
}
