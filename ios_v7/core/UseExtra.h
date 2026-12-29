#pragma once
#include "Expand.h"
#include "GuidedOrb.h"
#include "Projected.h"
namespace atx::expand {
struct Answer {
    int maxFloor=0,high=0,highRefs=0,highStrong=0,floorChecked=0;
    bool conflict=false;
    int route=0,tried=0,n=0,strict=0,index=-1;
    double pose[16]{},angle=0;
};
inline Answer resolve(const Pool& pool,const Response& x,void *orb,const uint8_t* gray,
                      int w,int h,double fx,double fy,double cx,double cy,const atx::mix::Orb* cache) {
    Answer ret;
    auto confirm=[&](const Candidate& p,int source,int index) {
        double v[24]{};
        ++ret.tried;
        int status=go_cached(orb,gray,w,h,fx,fy,cx,cy,1,p.pose,v,cache);
        if(status<0)throw std::runtime_error("additional ORB verification failed");
        if(!status || !(v[17]<=.35) || v[16]<(source==2?20:32) || v[20]<(source==2?8:10))return false;
        ret.route=source;ret.index=index;ret.n=int(v[16]);ret.strict=int(v[20]);ret.angle=v[17];
        std::copy_n(v,16,ret.pose);return true;
    };
    // A primary fit can only be checked when an independently fitted
    // above-floor hypothesis corroborates it. Repeated flooring alone is unsafe.
    int idx=0;
    for(const auto* p:{&x.first,&x.second}) {
        if(p->n>=40 && p->strong>=4 && p->quality>=20 && p->angle<=.5)
            for(int j=0;j<x.proposals;++j)if(local::close(p->pose,x.guesses+j*16)){
                if(confirm(*p,2,idx))return ret;
                break;
            }
        ++idx;
    }
    for(int i=0;i<std::min(3,pool.size);++i)
        if(confirm(pool.hints[i].c,3,i))break;
    // A planar maximum, however strong, is not sufficient. For every
    // alternative check the distribution and strength away from the floor
    // with a second descriptor and reject conflicting certified modes.
    if(!ret.route && pool.floors) {
        bool conflict=false;
        for(int j=0;j<std::min(pool.floors,3);++j) {
            const auto& p=pool.floor[j].c;
            ++ret.tried;
            double v[24]{};
            FloorSupport support{pool.level};
            int status=go_cached(orb,gray,w,h,fx,fy,cx,cy,1,p.pose,v,cache,&support);
            if(status<0)throw std::runtime_error("floor ORB verification failed");
            if(!status)continue;
            ++ret.floorChecked;
            if(v[16]>ret.maxFloor) {
                ret.maxFloor=int(v[16]);ret.high=support.high;
                ret.highRefs=support.views;ret.highStrong=support.strong;
            }
            if(!(v[16]>=32 && v[17]<=.35 && v[20]>=10 && v[21]<=.15 && v[22]<=3 &&
                 support.high>=4 && support.views>=2 && support.strong>=1))continue;
            if(ret.route && !local::close(ret.pose,v))conflict=true;
            if(v[16]<=ret.n)continue;
            ret.route=5;ret.index=j;ret.n=int(v[16]);ret.strict=int(v[20]);ret.angle=v[17];
            std::copy_n(v,16,ret.pose);
        }
        if(conflict){ret.route=0;ret.index=-1;ret.conflict=true;}
    }
    return ret;
}
}
