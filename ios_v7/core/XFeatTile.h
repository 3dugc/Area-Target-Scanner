#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// Call on an existing XFeatCoreML CPU Float32 handle after both D and ORB miss.
// The caller must supply at least 1200 rows of xy[2] and descriptor[64].
// Returns a row count or -1. Coordinates refer to the original Gray8 image.
int XFeatTileExtract(void* model, const uint8_t* gray, int width, int height,
                     int stride, float* xy, float* descriptors);
#ifdef __cplusplus
}
#endif
