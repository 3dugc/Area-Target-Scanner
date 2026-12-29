#pragma once
#include "XRoute.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace atx::recovery {
// On a failed normal XFeat estimate, ORB still sees the frame before any
// secondary proposal can be accepted. Poses map the scan into the optical camera.
using Center=std::array<double,3>;
inline Center center(const double* p) {
    Center c{};
    for(int i=0;i<3;++i)for(int j=0;j<3;++j)c[i]-=p[4*j+i]*p[4*j+3];
    return c;
}
inline bool near(const double* p,const double* q) {
    const auto a=center(p),b=center(q);
    double sum=0;
    for(int j=0;j<3;++j)sum+=(a[j]-b[j])*(a[j]-b[j]);
    return sum<=.25*.25;
}
inline bool canGuide(const Response& x) {
    if(x.accepted || x.proposals<2 || x.proposals>3)return false;
    for(int j=0;j<x.proposals;++j)for(int i=0;i<j;++i)
        if(near(x.guesses+16*i,x.guesses+16*j))return true;
    return false;
}
// Call only with a rigid pose that already passed GuidedOrb's full checks.
inline bool corroborated(const Response& x,const double* pose) {
    if(!pose || !canGuide(x))return false;
    constexpr double minTrace=2.992389396183491; // 1 + 2 cos(5 degrees)
    int count=0;
    for(int i=0;i<x.proposals;++i) {
        const double* q=x.guesses+16*i;
        if(!near(pose,q))continue;
        double trace=0;
        for(int j=0;j<12;++j)if(j%4!=3)trace+=pose[j]*q[j];
        if(trace>=minTrace && ++count==2)return true;
    }
    return false;
}
enum class Retry { None, Shift, Tile };
// Called once after visual, ORB, deferred and guided results have all failed.
// The additional pass must set allowDeferred=false and allowElevated=false.
inline Retry retry(const Response& x) {
    if(x.accepted)return Retry::None;
    int n=0,quality=0,trials=0;
    bool tile=false,weak=false;
    const Candidate* options[]={&x.first,&x.second};
    for(int i=0;i<(x.retry?2:1);++i) {
        const auto& a=*options[i];
        n=std::max(n,a.n);
        quality=std::max(quality,a.quality);
        trials=std::max(trials,a.trials);
        tile|=a.n>=12 && a.off>=4;
        weak|=a.accepted && a.strong<4;
    }
    tile|=n==0 && trials>=6;
    const bool shift=x.retry && n>=20 && quality>=8;
    if(tile && (quality<12 || weak || !shift))return Retry::Tile;
    return shift ? Retry::Shift : Retry::None;
}
} // namespace atx::recovery
