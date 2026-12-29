#pragma once

// Row-major FP32 unit descriptors [nq,64], [nm,64]. ids[nm] sorted, not
// necessarily consecutive. Allocate best,second and each of the five output
// arrays with nm elements. All buffers distinct. Return count or <0 on error.
// First: prefix=0, nq=min(N,800), oldCount=0, old* may be null.
// Retry: prefix=first nq, nq=N-prefix, query points to q+64*prefix;
// pass the same map, ids, best, second, the first call's count and its
// unfiltered first four outputs as old*. No prior nextM needed. Returned
// indices span the full query and map. Results ordered by reference then qi.
// Example with two disjoint sets of arrays named a and b:
// int n = incremental_match_bounded(0, m, q, nm, map, ids, best, second, 0,
//     nullptr,nullptr,nullptr,nullptr, a.qi,a.mi,a.score,a.nextQ,a.nextM,1);
// if (n >= 0 && retry) n = incremental_match_bounded(m,N-m,q+64*m,nm,map,ids,
//     best,second,n,a.qi,a.mi,a.score,a.nextQ,b.qi,b.mi,b.score,b.nextQ,b.nextM,1);
// Compile incremental.cpp as C++17, link -framework Accelerate.
// iOS build example in build.sh. Do not define ACCELERATE_NEW_LAPACK on iOS 16.0.
#ifdef __cplusplus
extern "C" {
#endif
int incremental_match_bounded(
    int prefix, int nq, const float* query, int nm, const float* map, const int* ids,
    float* best, float* second, int oldCount, const int* oldQ, const int* oldM,
    const float* oldScore, const float* oldNextQ,
    int* qi, int* mi, float* score, float* nextQ, float* nextM, int compact);
// Identical arguments except both calls use prefiltered mutual matches.
// Discard only rows rejected by the invariant 0.60 / 0.975 filters.
int incremental_match_filtered(
    int prefix, int nq, const float* query, int nm, const float* map, const int* ids,
    float* best, float* second, int oldCount, const int* oldQ, const int* oldM,
    const float* oldScore, const float* oldNextQ,
    int* qi, int* mi, float* score, float* nextQ, float* nextM, int compact);
#ifdef __cplusplus
}
#endif
