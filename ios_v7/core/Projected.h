#pragma once
#include "XRoute.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <tuple>

namespace atx::local {
struct Result {
    Candidate best;
    int calls=0, seedIndex=-1, radius=0;
};
inline bool useful(const Candidate& c) {
    // A plane alone can agree perfectly across two keypoint budgets.
    return c.n>=16 && c.quality>=8 && c.off>=2 && c.angle<=1.;
}
inline bool close(const double* p,const double* q) {
    double trace=0,distance2=0;
    for(int i=0;i<3;++i) {
        double d=0;
        for(int j=0;j<3;++j) {
            int a=4*j+i,b=4*j+3;
            trace+=p[a]*q[a];
            d+=p[a]*p[b]-q[a]*q[b];
        }
        distance2+=d*d;
    }
    return distance2<=.25*.25 && trace>=2.992389396183491;
}
// Supply the original unshifted features. Only call after priority matches failed.
inline Result recover(const Route& route,const Response& response,const float* xy,const float* desc,
                      int n,int width,int height,double fx,double fy,double cx,double cy) {
    Result r;
    if(response.accepted)return r;
    const auto& a=response.first;
    const auto& b=response.second;
    bool u=useful(a),v=response.retry && useful(b);
    if(!u && !v)return r;
    const bool first=u && (!v || std::tie(a.quality,a.n)>=std::tie(b.quality,b.n));
    const int winning=first?0:1;
    auto tryOne=[&](int i,int radius) {
        ++r.calls;
        const auto& seed=i==0?a:b;
        auto c=route.project(xy,desc,n,width,height,fx,fy,cx,cy,seed.pose,radius);
        if(!c.accepted)return false;
        if(!((u&&close(a.pose,c.pose))||(v&&close(b.pose,c.pose))))return false;
        r.best=c;r.seedIndex=i;r.radius=radius;
        return true;
    };
    if(tryOne(winning,40))return r;
    if(u && v && !std::equal(a.pose,a.pose+16,b.pose) && tryOne(1-winning,40))return r;
    tryOne(winning,64);
    return r;
}
} // namespace atx::local
