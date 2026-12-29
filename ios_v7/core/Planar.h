#pragma once
#include "IndependentORB.h"
#include "Robust.h"
#include <array>
#include <cmath>
namespace atx::evidence {
inline bool adjacent(const double* a,const double* b){
    double trace=0,sq=0;
    for(int i=0;i<3;i++){
        double d=0;
        for(int j=0;j<3;j++){
            int k=4*j+i;
            trace+=a[k]*b[k];d+=a[k]*a[4*j+3]-b[k]*b[4*j+3];
        }
        sq+=d*d;
    }
    return trace>=2.992389396183491 && sq<=.01;
}
inline bool possible(const Response& x) {
    auto qualifies=[](const Candidate& c){
        return c.n>=40 && c.off<=6 && c.angle>0 && c.angle<=.8;
    };
    return !x.accepted && x.retry && qualifies(x.first) && qualifies(x.second) &&
           x.first.seed>=16 && x.first.quality>=16 && x.first.strong>=3 && adjacent(x.first.pose,x.second.pose);
}
struct Check {
    int distinct=0,near=0,strong=0,views=0;
    double extent=0;
    bool attempted=false,accepted=false;
};
inline Check verify(const Response& x,const robust::Fits& fits,const mix::Map& map,
                    const mix::Orb& orb,int w,int h,double fx,double fy,double cx,double cy){
    Check out;
    const auto& final=fits.feedback;
    if(!possible(x)||fits.primary.reason!=5 || final.reason!=5 || final.after<50 ||
       !fits.haveCov || !adjacent(x.first.pose,final.pose) || !adjacent(x.second.pose,final.pose) ||
       w<=0 || h<=0 || orb.count<6 || orb.count>4096 || !orb.xy || !orb.desc ||
       map.count<=0 || !map.xyz || !map.ids || !map.desc)return out;
    out.attempted=true;
    std::array<unsigned char,4096> seen{};
    const double* a=final.pose;int last=-1;
    double minX=w,maxX=0,minY=h,maxY=0;
    const double radius=18.*std::max(w,h)/1920.;
    correspond(map,orb,[&](int index,int j,float distance,float left,float right){
        float next=std::min(left,right);
        if(!(distance<.90f*next))return;
        const auto* p=map.xyz+3*j;
        const double z=a[8]*p[0]+a[9]*p[1]+a[10]*p[2]+a[11];
        if(!(z>.05))return;
        const double x=orb.xy[2*index],y=orb.xy[2*index+1];
        if(!(x>=0&&x<w&&y>=0&&y<h))return;
        const double dx=fx*(a[0]*p[0]+a[1]*p[1]+a[2]*p[2]+a[3])/z+cx-x;
        const double dy=fy*(a[4]*p[0]+a[5]*p[1]+a[6]*p[2]+a[7])/z+cy-y;
        double d=dx*dx+dy*dy;if(!(d<radius*radius))return;
        if(map.ids[j]!=last){last=map.ids[j];++out.views;}
        auto& flags=seen[index];flags|=1;
        if(d<radius*radius*4./9.)flags|=2;
        if(distance<.85f*next)flags|=4;
        minX=std::min(minX,x);minY=std::min(minY,y);
        maxX=std::max(maxX,x);maxY=std::max(maxY,y);
    });
    for(int i=0;i<orb.count;i++){
        auto flag=seen[i];out.distinct+=flag&1;out.near+=(flag>>1)&1;out.strong+=(flag>>2)&1;
    }
    if(out.distinct)out.extent=std::hypot(maxX-minX,maxY-minY);
    out.accepted=out.distinct>=6 && out.near>=4 && out.strong>=2 && out.views>=3 &&
                 out.extent>=.125*std::min(w,h);
    return out;
}
}
