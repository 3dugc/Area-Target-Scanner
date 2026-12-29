#include "PoseFilter.h"
#include <opencv2/geometry.hpp>
#include <algorithm>
#include <cmath>

namespace atx::measurement {
namespace {
constexpr double rad=CV_PI/180.;
inline double sq(double x){return x*x;}
static Info diagonal(double degrees,double metres){
    Info a=Info::zeros();
    for(int i=0;i<6;i++)a(i,i)=i<3?sq(degrees*rad):sq(metres);
    return a;
}
static bool valid(const Pose& v){
    for(double x:v.t.val)if(!std::isfinite(x))return false;
    for(double x:v.R.val)if(!std::isfinite(x))return false;
    return std::abs(cv::determinant(v.R)-1.)<1.e-4 && cv::norm(v.R.t()*v.R-Mat::eye())<1.e-4;
}
static double degrees(const Mat& r){
    return std::acos(std::clamp(.5*(cv::trace(r)-1.),-1.,1.))/rad;
}
static Info adjoint(const Pose& p){
    auto t=p.t;
    const Mat a=Mat(0,-t[2],t[1],t[2],0,-t[0],-t[1],t[0],0)*p.R;
    Info out=Info::zeros();
    for(int j=0;j<3;++j)for(int k=0;k<3;++k){
        out(j,k)=out(j+3,k+3)=p.R(j,k);
        out(j+3,k)=a(j,k);
    }
    return out;
}
static bool plausible(const Info& u){
    for(double x:u.val)if(!std::isfinite(x)||std::abs(x)>1.)return false;
    if(cv::norm(u-u.t())>1.e-10)return false;
    bool ok=false;
    u.inv(cv::DECOMP_CHOLESKY,&ok);
    return ok;
}
static Delta difference(const Pose& a,const Pose& b){
    const Mat r=a.R*b.R.t();
    Vec dr;cv::Rodrigues(r,dr);
    const Vec dt=a.t-r*b.t;
    return {dr[0],dr[1],dr[2],dt[0],dt[1],dt[2]};
}
}
void Filter::clear() noexcept{
    size_=head_=0;previous_=epoch_=0;active_=false;
}
void Filter::push(const Sample& s){
    history_[head_]=s;head_=(head_+1)%history_.size();
    size_=std::min(size_+1,history_.size());
}
Output Filter::ingest(const Input& in){
    Output result{};
    auto reset=[&](){clear();result.reset=true;};
    if(in.visual&&!valid(*in.visual)){
        reset();result.decision=Decision::InvalidVisual;return result;
    }
    if(in.visual){result.pose=*in.visual;result.decision=Decision::Visual;}
    if(in.arrival<in.capture){reset();result.decision=Decision::BadClock;return result;}
    if(in.arrival-in.capture>age){reset();result.decision=Decision::Stale;return result;}
    if(!in.world||!valid(*in.world)){reset();result.decision=Decision::InvalidTracking;return result;}
    const Pose& w=*in.world;
    if(active_){
        if(in.epoch!=epoch_||in.capture<=previous_||in.capture-previous_>age)reset();
        else{
            double dt=(in.capture-previous_)*1.e-9;
            if(cv::norm(w.t-last_.t)>std::max(.5,dt)||degrees(w.R.t()*last_.R)>65.)reset();
        }
    }
    last_=w;previous_=in.capture;epoch_=in.epoch;active_=true;
    if(!in.visual)return result;
    if(!in.unit){result.decision=Decision::Unmeasured;return result;}
    if(!plausible(*in.unit)){result.decision=Decision::InvalidInfo;return result;}
    const auto& visual=*in.visual;
    const Info sigma=(*in.unit)*144.+diagonal(.07,.0015);
    const Info process=diagonal(.4,.012);
    const Pose inv=w.inverse();
    Info H=Info::zeros();Delta b=Delta::all(0.);
    struct Term { Delta error; Info information,covariance; };
    std::array<Term,8> terms;
    int count=0;
    for(size_t i=0;i<size_;++i){
        const auto& s=history_[(head_+history_.size()-i-1)%history_.size()];
        if(in.capture-s.capture>age)break;
        const double elapsed=(in.capture-s.capture)*1.e-9;
        Pose d=inv*s.world;
        const double metres=cv::norm(d.t);
        if(metres>1.5)continue;
        const Delta err=difference(d*s.raw,visual);
        if(cv::norm(Vec(err[0],err[1],err[2]))>6*rad || cv::norm(Vec(err[3],err[4],err[5]))>.25)continue;
        const Info A=adjoint(d);
        const double noise=.2+elapsed+.8*metres+degrees(d.R)/60.;
        const Info cov=A*s.covariance*A.t()+process*noise;
        Delta test;
        if(!cv::solve(sigma+cov,err,test,cv::DECOMP_CHOLESKY))continue;
        double dist=err.dot(test);
        if(!(dist>=0 && dist<=100))continue;
        bool ok=false;
        const Info information=cov.inv(cv::DECOMP_CHOLESKY,&ok);
        const Info weight=information*(1./(1.+dist/16.));
        if(!ok)continue;
        terms[count]={err,information,sigma+cov};
        H+=weight;b+=weight*err;++count;
    }
    // Only the raw, independent visual measurement may seed the next query.
    push({in.capture,w,visual,sigma});
    if(!count)return result;
    bool ok=false;
    Info primary=sigma.inv(cv::DECOMP_CHOLESKY,&ok);
    const double shrink=1./std::sqrt(double(count));
    Delta dx;
    if(!ok||!cv::solve(primary+H*shrink,b*shrink,dx,cv::DECOMP_CHOLESKY)){
        result.decision=Decision::InvalidInfo;return result;
    }
    // Build a second information system only when three recent raw observations
    // exist. Estimate each robust weight after the conservative first solve.
    if(count>=3){
        auto ratio=[&](int i){
            const double trace=sigma(i,i)+sigma(i+1,i+1)+sigma(i+2,i+2);
            return trace/(3.*process(i,i));
        };
        const double relative=std::max(ratio(0),ratio(3));
        const double factor=relative/(1.+relative);
        const double scale=shrink+(1.-shrink)*factor;
        Info H2=Info::zeros();Delta rhs=Delta::all(0.);
        bool ready=true;
        for(int k=0;k<count;++k){
            const auto& t=terms[k];
            Delta v=t.error-dx,solved;
            if(!cv::solve(t.covariance,v,solved,cv::DECOMP_CHOLESKY)){ready=false;break;}
            const double q=v.dot(solved);
            if(!(q>=0. && std::isfinite(q))){ready=false;break;}
            const Info weight=t.information*(1./(1.+q/16.));
            H2+=weight;rhs+=weight*t.error;
        }
        Delta proposal;
        if(ready && cv::solve(primary+H2*scale,rhs*scale,proposal,cv::DECOMP_CHOLESKY)){
            const double cost=proposal.dot(primary*proposal);
            auto magnitude=[](const Delta& x,int k){return cv::norm(Vec(x[k],x[k+1],x[k+2]));};
            const double shift=magnitude(proposal,3),angle=magnitude(proposal,0)/rad;
            if(cost>=0. && cost<=36. && std::isfinite(shift+angle)){
                if(shift<=.12 && angle<=3.5)dx=proposal;
                else{
                    int agree=0;
                    for(int k=0;k<count;++k){
                        const Delta residual=terms[k].error-proposal;
                        if(magnitude(residual,3)<=.06 && magnitude(residual,0)<=1.5*rad)++agree;
                    }
                    if(agree>=3 && 2*agree>=count){
                        // Round slightly inwards so the final bound cannot fail from roundoff.
                        const double step=std::min(.12/std::max(shift,1.e-12),3.5/std::max(angle,1.e-12));
                        dx=proposal*(step*(1.-1.e-12));
                    }
                }
            }
        }
    }
    result.cost=dx.dot(primary*dx);
    const Vec dr(dx[0],dx[1],dx[2]),dt(dx[3],dx[4],dx[5]);
    result.shift=cv::norm(dt);result.angle=cv::norm(dr)/rad;
    if(!(result.shift<=.12 && result.angle<=3.5 && result.cost>=0. && result.cost<=36.)){
        result.decision=Decision::Inconsistent;return result;
    }
    Mat R;cv::Rodrigues(dr,R);
    Pose updated=Pose{R,dt}*visual;
    if(!valid(updated)){result.decision=Decision::Inconsistent;return result;}
    result.pose=updated;result.used=count;result.decision=Decision::Fused;
    return result;
}
}
