#pragma once
#include "XRoute.h"
#include "visual_localizer.h"  // aux variant exposing vl_probe_frame_out
#include "GuidedOrb.h"
#include <Accelerate/Accelerate.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <stdexcept>

// Q as implemented by refine.py + probe_combo.py. Use AFTER N2's final choice.
// This layer uses original full-image XRoute results and the unmodified VLResult.
// All poses are optical camera-from-scan, except raw and probe (v7 camera axes).
namespace atx::check {
enum class Source { Other, XFeat, V7 };
struct Result {
    bool refined=false,added=false;
    double pose[16]={}; // valid only when refined
    int inliers=0;      // replace support/confidence only when added
    double confidence=0.;
    int probeStatus=0;  // 0 skipped, 1 executed
    VLResult probe{};
    VLDebugInfo probeDebug{};
    int proposals=0;
    double guesses[32]={};
    int localStatus=-1; // -1 skipped, 0 rejected, 1 returned a guided pose
    double local[24]={};
};
namespace detail {
inline std::array<double,3> center(const double* p) {
    std::array<double,3> c{};
    // -R^T t. Row-major homogeneous pose with 4 columns.
    for(int i=0;i<3;++i)
        for(int j=0;j<3;++j)c[i]=std::fma(-p[4*j+i],p[4*j+3],c[i]);
    return c;
}
inline bool nearby(const double* a,const double* b,bool twice=false) {
    const auto x=center(a),y=center(b);
    double d2=0,trace=0;
    for(int i=0;i<3;++i){
        const double d=x[i]-y[i];d2=std::fma(d,d,d2);
        double v=0;
        for(int j=0;j<3;++j)v=std::fma(a[4*j+i],b[4*j+i],v);
        trace+=v;
    }
    // 1 + 2*cos(5 or 10 degrees), including both boundary values.
    return std::sqrt(d2)<=(twice?.50:.25) && trace>=(twice?2.9696155060244163:2.992389396183491);
}
inline void optical(const VLResult& raw,double* p) {
    for(int i=0;i<16;++i)p[i]=(i>=4 && i<12)?-double(raw.pose[i]):double(raw.pose[i]);
}
inline double det(const double* a) {
    return a[0]*(a[4]*a[8]-a[5]*a[7])-a[1]*(a[3]*a[8]-a[5]*a[6])+a[2]*(a[3]*a[7]-a[4]*a[6]);
}
inline void midpoint(const double* a,const double* b,double* pose) {
    // Project R_a + R_b onto SO(3), then average camera centers in scan space.
    // LAPACK matrices use column-major indexing, all application poses row-major.
#ifdef ACCELERATE_NEW_LAPACK
    using Integer=__LAPACK_int;
#else
    using Integer=__CLPK_integer;
#endif
    Integer n=3,info=0,iw[24],lwork=256;
    char task='A';
    double sum[9],u[9],vt[9],s[3],work[256];
    for(int i=0;i<3;++i)for(int j=0;j<3;++j)sum[3*j+i]=a[4*i+j]+b[4*i+j];
    dgesdd_(&task,&n,&n,sum,&n,s,u,&n,vt,&n,work,&lwork,iw,&info);
    if(info)throw std::runtime_error("Q rotation SVD failed");
    const double sign=det(u)*det(vt)<0.?-1.:1.;
    const auto ca=center(a),cb=center(b);
    for(int i=0;i<3;++i){
        double translation=0;
        for(int j=0;j<3;++j){
            double r=u[i]*vt[3*j];
            r=std::fma(u[i+3],vt[3*j+1],r);
            r=std::fma(sign*u[i+6],vt[3*j+2],r);
            pose[4*i+j]=r;
            translation=std::fma(-r,(ca[j]+cb[j])*.5,translation);
        }
        pose[4*i+3]=translation;
    }
    pose[12]=pose[13]=pose[14]=0.;pose[15]=1.;
}
} // namespace detail
inline bool cross_needed(const Response& x) {
    const auto &a=x.first,&b=x.second;
    // Bridge.cpp encodes a deferred selection as a negative budget.
    return !x.deferred && x.selected==1200 && x.retry && a.accepted && b.accepted &&
        std::max(a.angle,b.angle)<=.5 && b.strong<=a.strong && b.rms>=a.rms &&
        detail::nearby(a.pose,b.pose);
}
inline bool cross_pose(const Response& x,const VLResult& probe,const VLDebugInfo& debug,double* pose) {
    if(!cross_needed(x) || probe.state!=1 || probe.matched_features<12 ||
       !(debug.best_inlier_ratio>=.5f) || debug.akaze_triggered)return false;
    double p[16];detail::optical(probe,p);
    if(!detail::nearby(p,x.first.pose,true)||!detail::nearby(p,x.second.pose,true))return false;
    detail::midpoint(x.pose,p,pose);
    return true;
}
// Supply space for two 4x4 proposals. Ordering is stable for equal angles and support.
inline int local_proposals(const Response& x,const VLResult& raw,const VLDebugInfo& debug,double* proposals) {
    if(x.selected!=0 || !x.retry || debug.akaze_triggered)return 0;
    auto eligible=[](const Candidate& c) {
        return c.accepted && c.angle>.5 && c.strong>=4 && c.off>=8;
    };
    const auto &a=x.first,&b=x.second;
    if(!eligible(a)||!eligible(b))return 0;
    if(raw.state==1 && raw.matched_features>0 && raw.matched_features<=16){
        detail::optical(raw,proposals);
        return 1;
    }
    if(raw.state!=2 || !detail::nearby(a.pose,b.pose))return 0;
    const bool second=b.angle<a.angle || (b.angle==a.angle && b.n>a.n);
    std::copy_n(second?b.pose:a.pose,16,proposals);
    std::copy_n(second?a.pose:b.pose,16,proposals+16);
    return 2;
}
// Only call for the exact proposals returned above and the corresponding go_query result.
inline bool local_pose(const VLResult& raw,int status,const double* local,
                       int count,const double* proposals,double* pose) {
    if(status!=1 || !(local[17]<=.5) || count<1 || count>2)return false;
    if(raw.state==1){
        const int n=int(local[16]),base=raw.matched_features;
        if(n<std::max(20,base+10) || 2*n<3*base)return false;
    }
    for(int i=0;i<count;++i)if(!detail::nearby(local,proposals+16*i))return false;
    std::copy_n(local,16,pose);
    return true;
}

// Serialized calls, indexed ORB-only mode 0. Use the same VL handle as the main
// route, but the aux probe API with private history. Do not call vl_process_frame_out
// for the probe. Pixels must be packed Gray8, with stride equal to width.
// Pass V7 for both original ORB hits and unresolved losses. Do not pass V7 when
// a deferred, guided, projected, shifted or tiled result won. Use Other for them.
// Keep the original source and support for refinements. For added poses only,
// replace the source with orbLocal, set valid=true and use inliers/confidence.
inline Result apply(const Response& x,Source source,const VLResult& raw,const VLDebugInfo& debug,
                    VLHandle h,void* guided,const uint8_t* pixels,int w,int ht,
                    float fx,float fy,float cx,float cy,const atx::mix::Orb* cache) {
    Result out;
    if(source==Source::XFeat && cross_needed(x)){
        out.probeStatus=vl_probe_frame_out(h,pixels,w,ht,fx,fy,cx,cy,&out.probe,&out.probeDebug);
        if(out.probeStatus!=1)throw std::runtime_error("Q isolated ORB probe failed");
        out.refined=cross_pose(x,out.probe,out.probeDebug,out.pose);
    }else if(source==Source::V7){
        out.proposals=local_proposals(x,raw,debug,out.guesses);
        if(out.proposals){
            out.localStatus=go_cached(guided,pixels,w,ht,fx,fy,cx,cy,out.proposals,out.guesses,out.local,cache);
            if(out.localStatus!=0 && out.localStatus!=1)throw std::runtime_error("Q guided ORB check failed");
            out.refined=local_pose(raw,out.localStatus,out.local,out.proposals,out.guesses,out.pose);
            if(out.refined && raw.state==2){
                out.added=true;
                out.inliers=int(out.local[16]);
                out.confidence=std::min(1.,out.inliers/50.);
            }
        }
    }
    return out;
}
} // namespace atx::check
