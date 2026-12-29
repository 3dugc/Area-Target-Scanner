#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
// Prefer an Xcode-compiled model (.mlmodelc). Use cpuOnly=1 for XFeat640FP32.
// Each handle is single-caller. The last error is local to the calling thread.
void* XFeatCoreMLCreate(const char* modelPath, int cpuOnly);
void XFeatCoreMLDestroy(void* model);
const char* XFeatCoreMLError(void);
// Gray8, landscape 4:3. Caller allocates 2*maxPoints and 64*maxPoints floats.
// Returns the actual number of rows or -1. Optional timingsMs holds 3 doubles.
int XFeatCoreMLExtract(void* model, const uint8_t* gray, int width, int height,
                       int stride, int maxPoints, float* xy, float* desc, double* timingsMs);
#ifdef __cplusplus
}
#endif
