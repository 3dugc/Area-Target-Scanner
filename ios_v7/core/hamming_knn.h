#pragma once

#include <opencv2/core.hpp>
#if CV_VERSION_MAJOR >= 5
#include <opencv2/features.hpp>
#else
#include <opencv2/features2d.hpp>
#endif
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#if defined(__APPLE__) && defined(__aarch64__)
#include <arm_neon.h>
#include <dispatch/dispatch.h>
#include <exception>
#endif

// Single train matrix, no mask, NORM_HAMMING, k=2. Indices address the
// original input rows. A missing neighbour never passes the ratio test.
namespace vl_hamming {
struct Nearest {
    int first = -1, second = -1;
    float distance = 0, next = 0;

    bool passes(float ratio) const { return second >= 0 && distance < ratio * next; }
};

using Rows = std::vector<Nearest>;

#if defined(__APPLE__) && defined(__aarch64__)
namespace detail {
// (distance, row) in unsigned order. This also reproduces OpenCV's tie
// breaking across vector lanes and across the boundary between workers.
constexpr uint32_t missing = UINT32_MAX;
constexpr int maxRows = 65535;

struct FourBest {
    uint32x4_t first = vdupq_n_u32(missing);
    uint32x4_t second = vdupq_n_u32(missing);

    void add(uint32x4_t key) {
        second = vminq_u32(second, vmaxq_u32(first, key));
        first = vminq_u32(first, key);
    }
};

inline Nearest unpack(uint32_t a, uint32_t b) {
    Nearest result;
    if (a != missing) {
        result.first = int(a & 0xffff);
        result.distance = float(a >> 16);
    }
    if (b != missing) {
        result.second = int(b & 0xffff);
        result.next = float(b >> 16);
    }
    return result;
}

inline Nearest reduce(const FourBest& v) {
    uint32_t first = missing, second = missing;
    for (auto rank : {v.first, v.second}) {
        uint32_t keys[4];
        vst1q_u32(keys, rank);
        for (uint32_t key : keys) {
            second = std::min(second, std::max(first, key));
            first = std::min(first, key);
        }
    }
    return unpack(first, second);
}

// The last group can have fewer than four queries. AKAZE's 61-byte rows
// require three zero bytes on both sides. Never read past a row of an ROI.
inline cv::Mat padded(const cv::Mat& src, int rows, int bytes) {
    if (src.cols == bytes && src.rows == rows) return src;
    cv::Mat dst = cv::Mat::zeros(rows, bytes, CV_8UC1);
    for (int i = 0; i < src.rows; ++i)
        std::memcpy(dst.ptr(i), src.ptr(i), src.cols);
    return dst;
}

template<int Bytes>
struct Descriptor {
    static_assert(Bytes == 32 || Bytes == 64);
    uint8x16_t parts[Bytes / 16];

    explicit Descriptor(const unsigned char* p) {
        for (int i = 0; i < Bytes / 16; ++i) parts[i] = vld1q_u8(p + i * 16);
    }

    uint8x16_t counts(const Descriptor& b) const {
        auto total = vcntq_u8(veorq_u8(parts[0], b.parts[0]));
        for (int i = 1; i < Bytes / 16; ++i)
            total = vaddq_u8(total, vcntq_u8(veorq_u8(parts[i], b.parts[i])));
        return total;
    }
};

template<int Bytes>
inline uint32x4_t distance4(const Descriptor<Bytes>* q, const Descriptor<Bytes>& t) {
    const auto ab = vpaddq_u8(q[0].counts(t), q[1].counts(t));
    const auto cd = vpaddq_u8(q[2].counts(t), q[3].counts(t));
    // At most 128 per byte after the second pairwise add. Widen from here.
    return vpaddlq_u16(vpaddlq_u8(vpaddq_u8(ab, cd)));
}

template<int Bytes, int Columns>
inline void block(const cv::Mat& q, const cv::Mat& train, int j, int rows,
                  FourBest* forward, Rows& reverse) {
    using Row = Descriptor<Bytes>;
    const Row t0(train.ptr(j));
    const Row t1(train.ptr(j + Columns - 1));
    FourBest back[Columns];
    uint32x4_t ids = {0, 1, 2, 3};
    const auto stride = q.step[0];
    for (int i = 0; i < q.rows; i += 4) {
        const auto* p = q.ptr(i);
        const Row group[] = {Row(p), Row(p + stride), Row(p + 2 * stride), Row(p + 3 * stride)};
        const auto mask = vcgeq_u32(ids, vdupq_n_u32(rows));
        auto best = forward[i / 4];
        for (int k = 0; k < Columns; ++k) {
            const auto d = distance4(group, k == 0 ? t0 : t1);
            best.add(vsliq_n_u32(vdupq_n_u32(j + k), d, 16));
            back[k].add(vorrq_u32(mask, vsliq_n_u32(ids, d, 16)));
        }
        forward[i / 4] = best;
        ids = vaddq_u32(ids, vdupq_n_u32(4));
    }
    for (int k = 0; k < Columns; ++k) reverse[j + k] = reduce(back[k]);
}

struct Search {
    const cv::Mat& query;
    const cv::Mat& train;
    Rows& reverse;
    int rows;
    std::vector<FourBest> forward[2];
    std::exception_ptr errors[2];

    void range(int begin, int end, int worker) {
        auto* table = forward[worker].data();
        if (query.cols == 32) {
            for (; begin + 1 < end; begin += 2)
                block<32, 2>(query, train, begin, rows, table, reverse);
            if (begin < end) block<32, 1>(query, train, begin, rows, table, reverse);
        } else {
            for (; begin < end; ++begin)
                block<64, 1>(query, train, begin, rows, table, reverse);
        }
    }

    static void run(void* context, size_t worker) noexcept {
        auto& s = *static_cast<Search*>(context);
        const int middle = (s.train.rows / 4) * 2;
        try {
            s.range(worker ? middle : 0, worker ? s.train.rows : middle, int(worker));
        } catch (...) {
            s.errors[worker] = std::current_exception();
        }
    }
};
} // namespace detail
#endif

// If unsupported, leave both outputs untouched for the caller's BFMatcher.
inline bool accelerated(const cv::Mat& query, const cv::Mat& train, Rows& forward, Rows& reverse) {
#if defined(__APPLE__) && defined(__aarch64__)
    if (query.dims != 2 || train.dims != 2 || query.empty() || train.empty() ||
        query.type() != CV_8UC1 || train.type() != CV_8UC1 || query.cols != train.cols ||
        (query.cols != 32 && query.cols != 61) || &forward == &reverse ||
        query.rows > detail::maxRows || train.rows > detail::maxRows)
        return false;

    const int bytes = query.cols == 32 ? 32 : 64;
    const auto q = detail::padded(query, (query.rows + 3) & ~3, bytes);
    const auto t = detail::padded(train, train.rows, bytes);
    forward.resize(query.rows);
    reverse.resize(train.rows);
    detail::Search search{q, t, reverse, query.rows, {}, {}};
    search.forward[0].resize(q.rows / 4);
    if (bytes == 32 && train.rows >= 4 && int64_t(query.rows) * train.rows >= 500000) {
        // Synchronous. Each half has a private table and disjoint reverse rows.
        search.forward[1].resize(q.rows / 4);
        dispatch_apply_f(2, dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0),
                         &search, detail::Search::run);
        for (const auto& error : search.errors)
            if (error) std::rethrow_exception(error);
        for (int i = 0; i < q.rows / 4; ++i) {
            auto& left = search.forward[0][i];
            const auto& right = search.forward[1][i];
            left.add(right.first);
            left.add(right.second);
        }
    } else {
        search.range(0, t.rows, 0);
    }
    for (int i = 0; i < query.rows; ++i) {
        const auto& v = search.forward[0][i / 4];
        forward[i] = detail::unpack(v.first[i % 4], v.second[i % 4]);
    }
    return true;
#else
    (void)query; (void)train; (void)forward; (void)reverse;
    return false;
#endif
}

inline Rows reference(cv::BFMatcher& matcher, const cv::Mat& query, const cv::Mat& train) {
    std::vector<std::vector<cv::DMatch>> matches;
    matcher.knnMatch(query, train, matches, 2);
    Rows rows(matches.size());
    for (size_t i = 0; i < matches.size(); ++i) {
        if (matches[i].empty()) continue;
        rows[i].first = matches[i][0].trainIdx;
        rows[i].distance = matches[i][0].distance;
        if (matches[i].size() > 1) {
            rows[i].second = matches[i][1].trainIdx;
            rows[i].next = matches[i][1].distance;
        }
    }
    return rows;
}

template<class Vocabulary>
inline bool accumulateWords(const cv::Mat& descriptors, const Vocabulary& vocabulary,
                            std::vector<float>& bow) {
#if defined(__APPLE__) && defined(__aarch64__)
    if (descriptors.dims != 2 || descriptors.empty() || descriptors.cols != 32 ||
        descriptors.type() != CV_8UC1 || descriptors.rows > detail::maxRows ||
        vocabulary.empty() || vocabulary.size() > detail::maxRows || bow.size() != vocabulary.size())
        return false;
    using Row = detail::Descriptor<32>;
    std::vector<Row> bank;
    bank.reserve(vocabulary.size());
    for (const auto& word : vocabulary) {
        if (word.descriptor.size() != 32) return false;
        bank.emplace_back(word.descriptor.data());
    }
    const auto q = detail::padded(descriptors, (descriptors.rows + 3) & ~3, 32);
    for (int i = 0; i < descriptors.rows; i += 4) {
        const Row group[] = {Row(q.ptr(i)), Row(q.ptr(i + 1)), Row(q.ptr(i + 2)), Row(q.ptr(i + 3))};
        uint32x4_t best = vdupq_n_u32(detail::missing);
        for (size_t j = 0; j < bank.size(); ++j) {
            const auto d = detail::distance4(group, bank[j]);
            best = vminq_u32(best, vsliq_n_u32(vdupq_n_u32(uint32_t(j)), d, 16));
        }
        // Preserve the original order of the floating point additions.
        for (int k = 0; k < std::min(4, descriptors.rows - i); ++k) {
            const auto id = best[k] & 0xffff;
            bow[id] += vocabulary[id].idf_weight;
        }
    }
    return true;
#else
    (void)descriptors; (void)vocabulary; (void)bow;
    return false;
#endif
}
} // namespace vl_hamming
