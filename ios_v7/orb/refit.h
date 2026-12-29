#pragma once
#include "rescue.h"

namespace rescue {
// The public legacy result uses AR camera axes. Reprojection uses optical
// axes. Flip the full rows, including translation, exactly once.
inline cv::Matx34d opticalProjection(const cv::Mat& k, const float* arFromScan) {
    cv::Matx34d p;
    for(int i=0;i<3;i++) for(int j=0;j<4;j++)
        p(i,j) = (i==0 ? 1.0 : -1.0) * arFromScan[4*i+j];
    return cv::Matx33d(k)*p;
}
inline bool substantiallyBetter(int before, int after) {
    return before>=0 && before<=50 && after>=20 &&
           after>=before+10 && 2*after>=3*before;
}
inline Result secondFit(const std::vector<Group>& groups,const cv::Mat& k,int w,int h,
                        const float* arFromScan) {
    const int count=int(support(groups,opticalProjection(k,arFromScan)).size());
    if (count>50) return {};
    Result next=recover(groups,k,w,h);
    if (!substantiallyBetter(count,next.count)) return {};
    return next;
}
} // namespace rescue
