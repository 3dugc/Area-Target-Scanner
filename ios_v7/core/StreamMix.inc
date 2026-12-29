// Harness only. One synchronous owner, cache lifetime limited to this image pair.
#include "OrbAccess.h"
namespace {
struct PairOwner {
    atx::Response first,second;
    atx::mix::Cache a,b;
    void* owner=nullptr;
    int stage=0,width=0,height=0;
    double intrinsics[4]={};
};
thread_local PairOwner pairOwner;
atx::Response cachedSolve(void* ptr,const float* xy,const float* desc,int n,int w,int h,const double* k,int flag) {
    auto& t=pairOwner;
    const bool main=flag==3;
    if(main) {
        t.owner=ptr;t.stage=0;t.width=w;t.height=h;
        std::copy_n(k,4,t.intrinsics);
    } else if(flag!=0 || t.owner!=ptr || t.stage!=1 || w!=t.width || h!=t.height ||
              !std::equal(k,k+4,t.intrinsics))throw std::invalid_argument("stale secondary input");
    t.stage=0;
    auto& r=main?t.first:t.second;
    r=static_cast<atx::Route*>(ptr)->estimate(xy,desc,n,w,h,k[0],k[1],k[2],k[3],main,main,main?&t.a:&t.b);
    t.stage=main?1:2;
    return r;
}
}
API int xroute_joint(void* owner,void* guided,const uint8_t* gray,int width,int height,const double* k,double* out) {
    auto& t=pairOwner;
    const bool ready=t.stage==2;
    t.stage=0;
    if(!owner || !guided || !k || !gray || !out || !ready || owner!=t.owner || t.width!=width || t.height!=height ||
        !std::equal(k,k+4,t.intrinsics))return -1;
    try {
        auto z=atx::mix::recover(t.first,t.second,t.a,t.b,atx::mix::view(guided),gray,width,height,k[0],k[1],k[2],k[3]);
        for(int v:{int(z.attempted),z.orb,z.strict,z.main,z.extra,z.cells,z.votes[0],z.votes[1],z.votes[2]})*out++=v;
        *out++=z.area;
        const auto& a=z.best;
        for(int v:{int(a.accepted),a.pairs,a.trials,a.n,a.quality,a.strong,a.off,a.seed})*out++=v;
        *out++=a.rms;*out++=a.angle;
        std::copy_n(a.pose,16,out);
        return a.accepted?1:0;
    }catch(const std::exception& e){error=e.what();return -2;}
}
