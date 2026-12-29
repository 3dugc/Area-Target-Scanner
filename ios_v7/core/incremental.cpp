// FP32 cosine for unit vectors. One reference at a time, no global score matrix.
#include "incremental.h"
#include <TargetConditionals.h>
#if !TARGET_OS_IPHONE
#define ACCELERATE_NEW_LAPACK
#endif
#include <Accelerate/Accelerate.h>
#include <algorithm>
#include <arm_neon.h>
#include <cstdint>
#include <limits>
#include <vector>

namespace {
constexpr float missing = -std::numeric_limits<float>::infinity();
constexpr int dim = 64;
struct Top {
    float first = missing, next = missing;
    int index = -1;
    void add(float x, int i) {
        if (x > first || (x == first && i < index)) {
            next = first;
            first = x;
            index = i;
        } else if (x > next) {
            next = x;
        }
    }
};

// Advance four column maxima and four partial row maxima together. Each lane
// visits indices in order. For equal scores the earlier index remains first.
inline void insert(float32x4_t x, int32x4_t i, float32x4_t& best,
                   float32x4_t& second, int32x4_t& index) {
    index = vbslq_s32(vcgtq_f32(x, best), i, index);
    second = vmaxq_f32(second, vminq_f32(x, best));
    best = vmaxq_f32(best, x);
}

Top scan(const float* row, int n, int qi, float* best, float* second, int* winner) {
    auto first = vdupq_n_f32(missing), next = first;
    auto ix = vdupq_n_s32(-1);
    int32x4_t columns = {0, 1, 2, 3};
    int j = 0;
    for (; j <= n - 4; j += 4) {
        auto x = vld1q_f32(row+j);
        auto a = vld1q_f32(best+j), b = vld1q_f32(second+j);
        auto which = vld1q_s32(winner+j);
        insert(x, vdupq_n_s32(qi), a, b, which);
        vst1q_f32(best+j, a);
        vst1q_f32(second+j, b);
        vst1q_s32(winner+j, which);
        insert(x, columns, first, next, ix);
        columns = vaddq_s32(columns, vdupq_n_s32(4));
    }
    Top top;
    if (j) {
        for (int l = 0; l < 4; ++l) top.add(first[l], ix[l]);
        top.next = std::max(top.next, vmaxvq_f32(next));
    }
    for (; j < n; ++j) {
        float x = row[j];
        top.add(x, j);
        if (x > best[j]) {
            second[j] = best[j];
            best[j] = x;
            winner[j] = qi;
        } else if (x > second[j]) {
            second[j] = x;
        }
    }
    return top;
}
}

// Top and scan above are the unchanged reductions from v7-xfeat-match-20261229.
// The old mutual pairs arrive unfiltered in reference then query order.
// A column's earlier winner cannot change to another earlier query. We only
// need to know if an appended query displaced it, not its previous identity.
#include <cmath>
namespace {
inline bool validMatch(float score,float q,float m) {
    if(!(score>.60f))return false;
    return std::sqrt(std::max(0.f,1.f-score)/std::max(1.e-7f,1.f-std::max(q,m)))<.975f;
}
template<bool filtered>
int matchImpl(
    int prefix, int nq, const float* query, int nm, const float* map, const int* ids,
    float* best, float* second, int oldCount, const int* oldQ, const int* oldM,
    const float* oldScore, const float* oldNextQ,
    int* qi, int* mi, float* score, float* nextQ, float* nextM, int compact) {
    if (prefix < 0 || nq < 0 || prefix > INT32_MAX - nq || nm < 0 ||
        oldCount < 0 || oldCount > nm || (oldCount && !prefix)) return -1;
    if (!nm) return 0;
    if ((!query && nq) || !map || !ids || !best || !second ||
        !qi || !mi || !score || !nextQ || !nextM ||
        (oldCount && (!oldQ || !oldM || !oldScore || !oldNextQ))) return -1;
    try {
        int count = 0, old = 0;
        std::vector<float> scratch;
        // Small GEMMs may use different FP reductions. Preserve the 400-row
        // kernel for a short tail, never scanning a padded row.
        const int padded = prefix == 800 && nq > 0 && nq < 400 ? 400 : nq;
        std::vector<float> tail;
        if (padded != nq) {
            tail.resize(size_t(padded)*dim);
            std::copy_n(query, size_t(nq)*dim, tail.data());
            query = tail.data();
        }
        std::vector<int> winner;
        std::vector<Top> forward(nq);
        if (!prefix) {
            std::fill(best, best+nm, missing);
            std::fill(second, second+nm, missing);
        }
        for (int start = 0, end; start < nm; start = end) {
            if (start && ids[start] < ids[start-1]) return -2;
            end = start + 1;
            while (end < nm && ids[end] == ids[start]) ++end;
            const int n = end - start;
            const int limit = std::max(1, (1 << 20) / n);
            // Retain the original tile boundaries, splitting each large tile
            // into at most 128 rows at a time to reduce the live score matrix.
            const int block = std::min({padded, limit, compact ? 128 : padded});
            scratch.resize(size_t(block) * n);
            // -1 means no new row has beaten the old maximum. A tie still
            // updates the runner-up via scan's min-max reduction.
            winner.assign(n, -1);
            for (int off = 0; off < nq; ) {
                // Respect the original global row boundaries. A reference
                // of width 874, for example, leaves a single last row
                // after row 1198. Accelerate reduces that row differently.
                const int inTile = (prefix+off) % limit;
                const int rows = std::min({nq-off, limit-inTile, block});
                const int gemmRows = (prefix+off < limit && prefix+nq <= limit)
                                     ? std::min(padded-off,block) : rows;
                cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasTrans,
                            gemmRows, n, dim, 1.f, query + size_t(off)*dim, dim,
                            map + size_t(start)*dim, dim, 0.f, scratch.data(), n);
                for (int i = 0; i < rows; ++i)
                    forward[off+i] = scan(scratch.data()+size_t(i)*n, n, off+i,
                                          best+start, second+start, winner.data());
                off += rows;
            }
            // Reference groups are contiguous, but oldM need not be sorted
            // inside one group. Keep every surviving prefix row in place.
            while (old < oldCount && oldM[old] < end) {
                int j = oldM[old];
                if (j < start || oldQ[old] < 0 || oldQ[old] >= prefix) return -3;
                if (winner[j-start] == -1 &&
                    (!filtered || validMatch(oldScore[old],oldNextQ[old],second[j]))) {
                    if (count == nm) return -3;
                    qi[count] = oldQ[old];
                    mi[count] = j;
                    score[count] = oldScore[old];
                    nextQ[count] = oldNextQ[old];
                    nextM[count++] = second[j];
                }
                ++old;
            }
            for (int i = 0; i < nq; ++i) {
                const auto& top = forward[i];
                if (top.index < 0) return -3;
                if (winner[top.index] != i) continue;
                if(filtered && !validMatch(top.first,top.next,second[start+top.index]))continue;
                if (count == nm) return -3;
                qi[count] = prefix + i;
                mi[count] = start + top.index;
                score[count] = top.first;
                nextQ[count] = top.next;
                nextM[count++] = second[start + top.index];
            }
        }
        return old == oldCount ? count : -3;
    } catch (...) { return -4; }
}

}
extern "C" int incremental_match_bounded(
    int prefix, int nq, const float* query, int nm, const float* map, const int* ids,
    float* best, float* second, int oldCount, const int* oldQ, const int* oldM,
    const float* oldScore, const float* oldNextQ,
    int* qi, int* mi, float* score, float* nextQ, float* nextM, int compact) {
    return matchImpl<false>(prefix,nq,query,nm,map,ids,best,second,
        oldCount,oldQ,oldM,oldScore,oldNextQ,qi,mi,score,nextQ,nextM,compact);
}
extern "C" int incremental_match_filtered(
    int prefix, int nq, const float* query, int nm, const float* map, const int* ids,
    float* best, float* second, int oldCount, const int* oldQ, const int* oldM,
    const float* oldScore, const float* oldNextQ,
    int* qi, int* mi, float* score, float* nextQ, float* nextM, int compact) {
    return matchImpl<true>(prefix,nq,query,nm,map,ids,best,second,
        oldCount,oldQ,oldM,oldScore,oldNextQ,qi,mi,score,nextQ,nextM,compact);
}
