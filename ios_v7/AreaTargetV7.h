#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ATV7_API __attribute__((visibility("default")))

// One caller at a time, one map per context. Keep the directory immutable
// until destruction. Query images are borrowed only for the duration of a call.
typedef struct ATV7Context ATV7Context;
typedef struct {
    float raw[16];       // row-major AR camera from scan, single image only
    float display[16];   // same axes, after short-window refinement
    float confidence;
    int32_t inliers;
    int32_t window;
} ATV7Result;

ATV7_API ATV7Context* atv7_create(const char *compiledModel);
ATV7_API void atv7_destroy(ATV7Context *ctx);
// Relative filenames in directory: xfeat.bin, reference.orb, corrections.bin.
// The caller verifies all hashes and the source-scan binding before opening.
ATV7_API int atv7_load(ATV7Context *ctx, const char *database, const char *directory,
                       const char *xfeatSHA);
// Return 1 for a current visual observation, 0 for lost, negative on error.
// Intrinsics: [fx, fy, cx, cy]. AR pose is row-major world from camera.
// The visual stage receives just the Gray8 buffer and calibration.
ATV7_API int atv7_process(ATV7Context *ctx, const uint8_t *pixels, size_t size,
                          int width, int height, const float *intrinsics,
                          const float *worldFromCamera, uint64_t captureNs,
                          uint64_t delayNs, uint64_t epoch, ATV7Result *output);

// On-device index build. Mesh storage belongs to the caller and stays pinned
// until builder_destroy. Vertices use SIMD3<Float> stride (four floats), faces
// use three zero-based U32 indices. Views arrive in increasing database order.
typedef struct ATV7Builder ATV7Builder;
typedef int (*ATV7Cancelled)(void *);
ATV7_API ATV7Builder* atv7_builder_create(ATV7Context *ctx, const void *vertices,
        size_t vertexCount, const void *faces, size_t triangleCount,
        int selectedViews, int idCount);
ATV7_API void atv7_builder_destroy(ATV7Builder *builder);
// Input calibration is fx,fy,cx,cy. Camera pose is ARKit world-from-camera,
// row major. Return number of mesh hits or -1 on invalid input or failure.
ATV7_API int atv7_add_view(ATV7Builder *builder, int id, const uint8_t *gray, size_t size,
        int width, int height, const double *calibration, const double *pose);
ATV7_API int atv7_builder_write(ATV7Builder *builder, const char *emptyDirectory,
        ATV7Cancelled cancelled, void *user);

#ifdef __cplusplus
}
#endif
