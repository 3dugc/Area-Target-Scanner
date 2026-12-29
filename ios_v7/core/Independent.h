#pragma once
#include "Mix.h"
#include "visual_localizer.h"
#include <cmath>
#include <algorithm>
#include <array>

namespace atx::independent {
// Full-frame mutual matches formed before ORB without a pose-dependent search.
// The query chooses up to 800 points. Multiple keyframes observing the same
// query pixel only give one vote, assigned to the lowest residual.
struct Agreement {
    const mix::Cache& cache;
    int width,height;
    float fx,fy,cx,cy;
    int checked=0,accepted=0,inliers=0,count=0,close=0,cells=0,second=0;
    VLResult original{};
    static int validate(const VLResult* pose,void* data) noexcept {
        return static_cast<Agreement*>(data)->accept(*pose);
    }
    int accept(const VLResult& raw) noexcept {
        const auto& group=cache.points.empty()?cache.witness:cache.points;
        if(group.size()<64)return 1;
        checked=1;original=raw;inliers=raw.matched_features;
        struct Vote {float x,y; double d; int ref;};
        std::array<Vote,800> votes;
        const float* t=raw.pose;
        const double r=18.*std::max(width,height)/1920.;
        for (const auto& p:group) {
            const double z=-(t[8]*p.X+t[9]*p.Y+t[10]*p.Z+t[11]);
            if(!(z>.05))continue;
            const double u=fx*(t[0]*p.X+t[1]*p.Y+t[2]*p.Z+t[3])/z+cx-p.x;
            const double v=-fy*(t[4]*p.X+t[5]*p.Y+t[6]*p.Z+t[7])/z+cy-p.y;
            const double d=u*u+v*v;
            if(!(d<r*r))continue;
            int i=0;
            while(i<count && !(p.x==votes[i].x && p.y==votes[i].y))++i;
            if(i==count) {
                if(count>=int(votes.size()))continue;
                votes[count++]={p.x,p.y,d,p.ref};
            } else if (d<votes[i].d)votes[i]={p.x,p.y,d,p.ref};
        }
        int ids[12],n[12]={},views=0;
        unsigned mask=0;
        for(int i=0;i<count;i++){
            const auto& p=votes[i];
            close+=p.d<.25*r*r;
            const int x=std::clamp(int(4*p.x/width),0,3);
            const int y=std::clamp(int(4*p.y/height),0,3);
            mask|=1u<<(x+4*y);
            int j=0;while(j<views && ids[j]!=p.ref)++j;
            if(j==12)continue;
            if(j==views)ids[views++]=p.ref;
            ++n[j];
        }
        cells=__builtin_popcount(mask);
        std::sort(n,n+12);
        second=n[10];
        // A high ORB count need not spread across views or cells, but it
        // still requires independent point support for this pose.
        accepted=raw.matched_features>16 ? (count>=4 && close>=2)
                                          : (count>=8 && close>=4 && cells>=3 && second>=2);
        return accepted;
    }
};
}
