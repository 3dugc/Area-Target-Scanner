#pragma once
#include "Independent.h"
#include "XFeatCoreML.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>

namespace atx::independent {
// Quarter turns are only attempted when a real ORB fit is contradicted by
// the original upright feature search. Keep image, intrinsics, and outputs
// in the original unrotated optical-camera basis.
struct Quarter {
    Agreement& primary;
    const Route& route;
    void *model;
    const uint8_t *gray;
    struct Attempt {
        Response full{};
        int n=0,near=0,cells=0,second=0,count=0,dir=0;
        bool agreed=false,promoted=false;
    } trial[2];
    int attempts=0,pick=-1;
    bool failed=false;
    struct Buffers {
        uint8_t luma[480*360],canvas[640*480];
        float xy[2*1200],desc[64*1200];
    };
    static int verify(const VLResult* raw,void* context) noexcept {
        auto& me=*static_cast<Quarter*>(context);
        if(me.primary.accept(*raw))return 1;
        try{return me.check(*raw);}
        catch(...){me.failed=true;return 0;}
    }
    int check(const VLResult& raw) {
        const auto& p=primary;
        if(p.width!=1920 || p.height!=1440)return 0;
        auto temp=std::unique_ptr<Buffers>(new Buffers);
        for(int y=0;y<360;y++){
            for(int x=0;x<480;x++){
                int sum=0;
                for(int j=0;j<4;j++){
                    auto row=gray+size_t(4*y+j)*1920+4*x;
                    sum+=row[0]+row[1]+row[2]+row[3];
                }
                temp->luma[y*480+x]=uint8_t((sum+8)/16);
            }
        }
        std::fill_n(temp->canvas,640*480,127);
        for(int sign:{1,-1}){
            auto& out=trial[attempts++];
            out.dir=sign;
            for(int y=0;y<480;y++)for(int x=0;x<360;x++){
                int u=sign>0?479-y:y, v=sign>0?x:359-x;
                temp->canvas[y*640+140+x]=temp->luma[v*480+u];
            }
            double times[3]={};
            int got=XFeatCoreMLExtract(model,temp->canvas,640,480,640,1200,temp->xy,temp->desc,times);
            if(got<0||got>1200){failed=true;return 0;}
            for(int j=0;j<got;j++){
                const float x=temp->xy[2*j],y=temp->xy[2*j+1];
                if(!(x>=140&&x<500))continue;
                const float u=sign>0?479-y:y,v=sign>0?x-140:499-x;
                temp->xy[2*out.count]=u*4+1.5f;
                temp->xy[2*out.count+1]=v*4+1.5f;
                if(j!=out.count)std::memcpy(temp->desc+64*out.count,temp->desc+64*j,sizeof(float)*64);
                out.count++;
            }
            mix::Cache matches;matches.force=true;
            out.full=route.estimate(temp->xy,temp->desc,out.count,p.width,p.height,p.fx,p.fy,p.cx,p.cy,
                                    false,false,&matches);
            Agreement a{matches,p.width,p.height,p.fx,p.fy,p.cx,p.cy};
            a.accept(raw);
            out.n=a.count;out.near=a.close;out.cells=a.cells;out.second=a.second;
            out.agreed=a.checked && a.accepted;
            const auto& l=out.full.first;
            const auto& r=out.full.second;
            auto nearby=[](const double* a,const double* b,double metres,double degrees){
                double s=0,sum=0;
                for(int i=0;i<3;++i){
                    double d=0;
                    for(int j=0;j<3;++j){
                        d+=a[4*j+i]*a[4*j+3]-b[4*j+i]*b[4*j+3];
                        sum+=a[4*j+i]*b[4*j+i];
                    }
                    s+=d*d;
                }
                return s<=metres*metres && sum>=1+2*std::cos(degrees*(3.141592653589793/180.));
            };
            double base[16];
            for(int i=0;i<16;i++)base[i]=(i>=4&&i<12)?-double(raw.pose[i]):raw.pose[i];
            // Prefix agreement alone is correlated. Require separate support from
            // the original ORB hypothesis and several reference viewpoints.
            const bool paired=out.count>800 && out.full.retry &&
                    l.angle<=.5 && r.angle<=.5 && std::min(l.n,r.n)>=20 &&
                    std::min(l.seed,r.seed)>=10 && std::min(l.quality,r.quality)>=6 &&
                    nearby(l.pose,r.pose,.12,3.);
            if(paired && !out.full.accepted && a.count>=8 && a.second>=2){
                const auto& m=(l.n>=r.n?l:r);
                const bool agrees=nearby(base,m.pose,.25,5.);
                const bool deep=std::min(l.off,r.off)>=8 && std::max(l.angle,r.angle)<=.45;
                const bool strong=std::min(l.n,r.n)>=40 && std::min(l.strong,r.strong)>=6;
                if((agrees && m.quality>=10) || (out.agreed && (deep || strong))){
                    out.promoted=true;
                    out.full.accepted=true;out.full.selected=l.n>=r.n?800:1200;
                    out.full.angle=m.angle;out.full.inliers=m.n;
                    std::copy_n(m.pose,16,out.full.pose);
                }
            }
            if(out.full.accepted) {
                if(out.agreed && a.count>=20 && a.close>=10 && out.full.inliers<96 &&
                   nearby(base,out.full.pose,.10,3.))return 1;
                pick=attempts-1;return 0;
            }
            if(out.agreed && !paired)return 1;

        }
        return 0;
    }
};
}
