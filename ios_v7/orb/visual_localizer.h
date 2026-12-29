/**
 * visual_localizer.h - C API for Visual Localizer native plugin
 *
 * Provides ORB feature extraction, BoW keyframe retrieval, feature matching,
 * and PnP RANSAC localization via an opaque handle interface.
 * Designed for P/Invoke from Unity C#.
 */
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

#ifdef _WIN32
  #define VL_API __declspec(dllexport)
#else
  #define VL_API __attribute__((visibility("default")))
#endif

typedef void* VLHandle;

typedef struct {
    int state;           /* 0=INITIALIZING, 1=TRACKING, 2=LOST */
    float pose[16];      /* T_C_S: row-major scan/world S → current AR camera C PnP result */
    float confidence;    /* [0,1] */
    int matched_features;
} VLResult;

/* Debug diagnostics for pipeline troubleshooting */
typedef struct {
    int orb_keypoints;       /* ORB keypoints detected in current frame */
    int candidate_keyframes; /* Number of candidate keyframes selected */
    int best_kf_id;          /* ID of best matching keyframe (-1 if none) */
    int best_raw_matches;    /* Raw KNN matches before Lowe ratio filter */
    int best_good_matches;   /* Good matches after Lowe ratio filter */
    int best_inliers;        /* PnP RANSAC inlier count */
    float best_bow_sim;      /* Best BoW similarity score */
    float best_inlier_ratio; /* Best inlier ratio (inliers/good_matches) */
    /* --- 新增字段（末尾追加，保持 ABI 向后兼容）--- */
    int akaze_triggered;     /* AKAZE fallback 是否触发 (0/1) */
    int akaze_keypoints;     /* AKAZE 特征点数（未触发时为 0）*/
    int akaze_best_inliers;  /* AKAZE 最佳 inlier 数（未触发时为 0）*/
    int consistency_rejected; /* 当前帧是否被一致性过滤拒绝 (0/1) */
} VLDebugInfo;

/* Lifecycle */
VL_API VLHandle vl_create(void);
VL_API void     vl_destroy(VLHandle handle);

/* Data loading (called from C# after SQLite read) */
VL_API int  vl_add_vocabulary_word(VLHandle handle, int word_id,
                                    const unsigned char* descriptor, int desc_len,
                                    float idf_weight);
VL_API int  vl_add_keyframe(VLHandle handle, int kf_id,
                             const float* pose_4x4,
                             const unsigned char* descriptors, int desc_count,
                             const float* points3d, const float* points2d);
/* Optional borrowed ORB storage, before vl_build_index. For validated maps only.
 * The caller must keep descriptors [n*32 bytes] and points3d [n*3 aligned
 * float32s] readable, contiguous and immutable until AFTER vl_destroy.
 * Pose [16 float32s] and points2d [n*2 float32s] are copied during this call.
 * Use vl_add_keyframe for temporary storage or n==0. Returns 1 or 0 on failure. */
VL_API int vl_add_keyframe_view(VLHandle handle, int kf_id,
    const float* pose_4x4, const unsigned char* descriptors, int desc_count,
    const float* points3d, const float* points2d);

VL_API int  vl_add_keyframe_akaze(VLHandle handle, int kf_id,
                                   const unsigned char* descriptors,
                                   int desc_count, int desc_len,
                                   const float* points3d, const float* points2d);
VL_API int  vl_build_index(VLHandle handle);

/* Frame processing */
/* Visual-only mode 0, indexed ORB-only map. Serialized calls on one handle.
 * 1 = ran (read out->state), -1 = invalid arguments, -2 = incompatible map/mode,
 * -3 = exception. Own probe history; vl_reset clears both histories. */
VL_API int vl_probe_frame_out(VLHandle handle, const unsigned char* image_data,
    int width, int height, float fx, float fy, float cx, float cy,
    VLResult* out, VLDebugInfo* debug);

VL_API VLResult vl_process_frame(VLHandle handle,
                                  const unsigned char* image_data,
                                  int width, int height,
                                  float fx, float fy, float cx, float cy,
                                  int has_unity_world_from_camera,
                                  const float* unity_world_from_camera_4x4);

/* Frame processing — out-parameter version (avoids struct-return ABI issues on iOS ARM64) */
/* Optional caller-owned buffers for the original image. Each descriptor occupies
 * 32 bytes and each point is two floats. A missing or undersized buffer yields
 * zero rows without truncation. No pointer is kept past the synchronous call. */
// Opt in only at startup of a standalone executable with private OpenCV.
// Returns 1 on success. Nothing is installed by default.
VL_API int vl_install_orb_scratch(void);
typedef struct VLOrbStats {
    unsigned long long calls, total, live, fallback, failed;
} VLOrbStats;
VL_API void vl_orb_scratch_stats(VLOrbStats* out);
typedef struct VLOrbFrame {
    float* xy;
    unsigned char* descriptors;
    int capacity;
    int count;
} VLOrbFrame;
/* Data W only. Synchronous callback returns 1 for accepted. No reentry. */
typedef int (*VLAcceptPose)(const VLResult*,void*);
VL_API void vl_process_frame_orb_checked(VLHandle handle,const unsigned char* image_data,
                int width,int height,float fx,float fy,float cx,float cy,VLOrbFrame* cache,
                VLAcceptPose check,void* context,VLResult* out_result);
VL_API void vl_process_frame_orb_out(VLHandle handle,const unsigned char* image_data,
                                    int width,int height,float fx,float fy,float cx,float cy,
                                    VLOrbFrame* cache,VLResult* out_result);

VL_API void vl_process_frame_out(VLHandle handle,
                                  const unsigned char* image_data,
                                  int width, int height,
                                  float fx, float fy, float cx, float cy,
                                  int has_unity_world_from_camera,
                                  const float* unity_world_from_camera_4x4,
                                  VLResult* out_result);

/* State management */
VL_API void vl_reset(VLHandle handle);

/* Per-handle recovery: 0=standard (default), 1=enhanced. Returns 1 on success,
 * 0 for null handles/unsupported modes. Invalid requests leave the choice
 * unchanged; reset preserves it. Geometry checks apply in both modes. */
VL_API int vl_set_recovery_mode(VLHandle handle, int mode);

/* Legacy alignment hook. It never changes the canonical T_C_S VLResult.pose;
 * runtime ownership of T_U_S composition is introduced in phase-1 task 4. */
VL_API void vl_set_alignment_transform(VLHandle handle, const float* at_4x4);

/* Debug diagnostics — writes last frame's pipeline stats to out_info */
VL_API void vl_get_debug_info(VLHandle handle, VLDebugInfo* out_info);

#ifdef __cplusplus
}
#endif
