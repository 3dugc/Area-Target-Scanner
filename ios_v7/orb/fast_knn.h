#pragma once
#include <opencv2/features.hpp>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>
#if defined(__aarch64__)
#include <arm_neon.h>
#if defined(__APPLE__)
#include <exception>
#include <dispatch/dispatch.h>
#endif
#endif

namespace fast_knn {
using Matches = std::vector<std::vector<cv::DMatch>>;
#if defined(__aarch64__)
namespace detail {
// Packed unsigned key = (exact Hamming distance, original row index).
// Equal distances always select the earlier row, including across SIMD lanes.
constexpr uint32_t missing = UINT32_MAX;
struct Top2 {
    uint32x4_t first = vdupq_n_u32(missing);
    uint32x4_t second = vdupq_n_u32(missing);
    void add(uint32x4_t key) {
        second = vminq_u32(second, vmaxq_u32(first, key));
        first = vminq_u32(first, key);
    }
};

inline void emit(std::vector<cv::DMatch>& row, int index, uint32_t a, uint32_t b) {
    row.reserve(2);
    for (uint32_t key : {a, b})
        if (key != missing) row.emplace_back(index, int(key & 65535), 0, float(key >> 16));
}

// Zero padding never reads beyond the source row, even for a strided ROI.
inline cv::Mat pack(const cv::Mat& src, int rows, int bytes) {
    if (src.cols == bytes && src.rows == rows) return src;
    cv::Mat padded = cv::Mat::zeros(rows, bytes, CV_8U);
    for (int i = 0; i < src.rows; ++i)
        std::memcpy(padded.ptr(i), src.ptr(i), src.cols);
    return padded;
}

template<int bytes>
inline void both(const cv::Mat& query, const cv::Mat& train, Matches& fwd, Matches& rev) {
    const cv::Mat q = pack(query, (query.rows + 3) & ~3, bytes);
    const cv::Mat t = pack(train, train.rows, bytes);
    std::vector<Top2> forward(q.rows / 4);
    fwd.clear(); fwd.resize(query.rows);
    rev.clear(); rev.resize(train.rows);
    for (int j = 0; j < t.rows; ++j) {
        Top2 reverse;
        const auto* target = t.ptr(j);
        const uint32x4_t trainId = vdupq_n_u32(j);
        uint32x4_t queryIds = {0, 1, 2, 3};
        for (int i = 0; i < q.rows; i += 4) {
            const auto counts = [&](const uint8_t* p) {
                uint8x16_t s = vcntq_u8(veorq_u8(vld1q_u8(p), vld1q_u8(target)));
                for (int k = 16; k < bytes; k += 16)
                    s = vaddq_u8(s, vcntq_u8(veorq_u8(vld1q_u8(p + k), vld1q_u8(target + k))));
                return s;
            };
            const auto ab = vpaddq_u8(counts(q.ptr(i)), counts(q.ptr(i+1)));
            const auto cd = vpaddq_u8(counts(q.ptr(i+2)), counts(q.ptr(i+3)));
            // At most 128 in each byte here. Widen before another reduction.
            const auto d = vpaddlq_u16(vpaddlq_u8(vpaddq_u8(ab, cd)));
            forward[i / 4].add(vsliq_n_u32(trainId, d, 16));
            const auto padding = vcgeq_u32(queryIds, vdupq_n_u32(query.rows));
            reverse.add(vorrq_u32(padding, vsliq_n_u32(queryIds, d, 16)));
            queryIds = vaddq_u32(queryIds, vdupq_n_u32(4));
        }
        uint32_t first = missing, second = missing;
        for (auto rank : {reverse.first, reverse.second}) {
            uint32_t keys[4];
            vst1q_u32(keys, rank);
            for (auto key : keys) {
                second = std::min(second, std::max(first, key));
                first = std::min(first, key);
            }
        }
        emit(rev[j], j, first, second);
    }
    for (int i = 0; i < query.rows; ++i) {
        const auto& top = forward[i / 4];
        emit(fwd[i], i, top.first[i % 4], top.second[i % 4]);
    }
}
#include "Blocked.h"
#include "TwoRanges.h"
} // namespace detail
#endif

// Unmasked NORM_HAMMING, k=2, with a single train matrix, no crossCheck.
// Return false without touching outputs for unsupported inputs or platforms.
inline bool match(const cv::Mat& query, const cv::Mat& train, Matches& fwd, Matches& rev) {
#if defined(__aarch64__)
    if (query.dims != 2 || train.dims != 2 || query.empty() || train.empty() ||
        query.type() != CV_8UC1 || train.type() != CV_8UC1 || query.cols != train.cols ||
        query.rows > 65535 || train.rows > 65535 || &fwd == &rev) return false;
    if (query.cols == 32) {
#if defined(__APPLE__) && defined(__aarch64__)
        detail::twoRanges(query,train,fwd,rev);
#else
        detail::blocked<2>(query, train, fwd, rev);
#endif
    }
    else if (query.cols == 61) detail::both<64>(query, train, fwd, rev);
    else return false;
    return true;
#else
    (void)query; (void)train; (void)fwd; (void)rev;
    return false;
#endif
}
} // namespace fast_knn
