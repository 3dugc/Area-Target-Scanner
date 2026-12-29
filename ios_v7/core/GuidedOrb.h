#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#if defined(__GNUC__)
#define GO_EXPORT __attribute__((visibility("default")))
#else
#define GO_EXPORT
#endif
// One owner per handle. Finish adding all reference frames before querying.
GO_EXPORT void* go_create(void);
GO_EXPORT void go_destroy(void* handle);
// Optional: attach an immutable packed file to a fresh go_create() handle.
// Returns the row count or a negative error. Do not edit or truncate the file
// before go_destroy(). A mapped instance does not accept go_add() calls.
GO_EXPORT int go_map(void* handle, const char* path);
// Frames in nondecreasing id order. count groups of xyz[3] and desc[32].
// Copies inputs. Successful append returns 1, failure returns a negative code.
GO_EXPORT int go_add(void* handle, int id, int count, const float* xyz, const uint8_t* desc);
// Packed Gray8. n=0..3 row-major optical camera-from-scan 4x4 transforms.
// out[24] = pose[16], support, angle, rms, seed, strict, shift, turn, proposal index.
// 1 first verified proposal, 0 no match, -1 invalid input, -2 map error, -3 internal error.
GO_EXPORT int go_query(void* handle, const uint8_t* gray, int w, int h,
                       double fx, double fy, double cx, double cy,
                       int n, const double* proposals, double* out);
#undef GO_EXPORT
#ifdef __cplusplus
}
#endif

#ifdef __cplusplus
#include "Mix.h"
struct FloorSupport { float level;int high=0,views=0,strong=0; };
int go_cached(void*,const uint8_t*,int,int,double,double,double,double,int,const double*,double*,const atx::mix::Orb*,FloorSupport* detail=nullptr);
#endif
