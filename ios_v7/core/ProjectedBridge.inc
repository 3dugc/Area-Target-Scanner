#include "Projected.h"
API int xroute_recover(void* route,const float* xy,const float* desc,int n,int w,int h,
                       const double* k,const double* seeds,double* out) {
    if(!route||!k||!seeds||!out)return -1;
    try{
        atx::Response x{};
        x.retry=seeds[0]!=0;
        for(int i=0;i<2;++i) {
            auto& a=i==0?x.first:x.second;
            const double* s=seeds+1+20*i;
            a.n=int(s[0]);a.quality=int(s[1]);a.off=int(s[2]);a.angle=s[3];
            std::copy_n(s+4,16,a.pose);
        }
        auto z=atx::local::recover(*static_cast<atx::Route*>(route),x,xy,desc,n,w,h,k[0],k[1],k[2],k[3]);
        *out++=z.calls;*out++=z.seedIndex;*out++=z.radius;
        auto& c=z.best;
        for(int value:{int(c.accepted),c.pairs,c.trials,c.n,c.quality,c.strong,c.off,c.seed})*out++=value;
        *out++=c.rms;*out++=c.angle;
        std::copy_n(c.pose,16,out);
        return c.accepted?1:0;
    }catch(const std::exception& e){error=e.what();return -2;}
}
