#include "LandmarkWindow.h"
#include <opencv2/geometry.hpp>
#include <algorithm>
#include <cmath>
#include <limits>

namespace atx::bundle {
using namespace atx::measurement;
namespace {
constexpr double rad=CV_PI/180.;
constexpr int maxCameras=5,maxDepths=capacity*maxCameras,dim=6*maxCameras;
inline double squared(double x){return x*x;}
inline Vec part(const Delta& z,int i){return {z[i],z[i+1],z[i+2]};}
inline Mat skew(Vec x){return Mat(0,-x[2],x[1],x[2],0,-x[0],-x[1],x[0],0);}
inline Vec logSO(const Mat& r){
    // All usable updates have small principal angles. The library handles the pi singularity.
    Vec a;cv::Rodrigues(r,a);return a;
}
inline Pose step(const Delta& d) {
    Mat r;cv::Rodrigues(part(d,0),r);
    return {r,part(d,3)};
}
inline Delta diff(const Pose& a,const Pose& b) {
    Mat r=a.R*b.R.t();
    Vec turn=logSO(r),shift=a.t-r*b.t;
    return Delta(turn[0],turn[1],turn[2],shift[0],shift[1],shift[2]);
}
inline bool proper(const Pose& t) {
    return cv::norm(t.R*t.R.t()-Mat::eye())<1.e-4 &&
           std::abs(cv::determinant(t.R)-1.)<1.e-4 && std::isfinite(t.t.dot(t.t));
}
inline Info adjoint(const Pose& t) {
    Info result=Info::zeros();Mat h=skew(t.t)*t.R;
    for(int j=0;j<3;++j)for(int k=0;k<3;++k) {
        result(j,k)=result(j+3,k+3)=t.R(j,k);
        result(j+3,k)=h(j,k);
    }
    return result;
}
struct Frame {
    uint64_t time;
    Pose world,raw;
    Calibration k;
    Packet obs;
};
struct Edge {
    Pose transform;
    Info adj;
    double turnInfo,shiftInfo;
};
struct Landmark {
    uint32_t id;
    int first,lastFrame;
    const Observation* ref;
    double bound,z,precision,gradient;
};
struct Entry {
    int local,base,next;
    Delta cross;
};
static Edge edge(const Frame& a,const Frame& b) {
    Pose d=a.world.inverse()*b.world;
    // Project roundoff in the two tracker rotations back to SO(3).
    Mat u,vt;Vec s;cv::SVD::compute(d.R,s,u,vt);
    d.R=u*vt;
    const double scale=.2+double(b.time-a.time)*1.e-9+.8*cv::norm(d.t)+cv::norm(logSO(d.R))/(60.*rad);
    return {d,adjoint(d),1./(squared(.4*rad)*scale),1./(squared(.012)*scale)};
}
static bool validCalibration(Calibration k) {
    return k.fx>0. && k.fy>0. && k.fx<=1.e5 && k.fy<=1.e5 &&
        std::abs(k.cx)<1.e5 && std::abs(k.cy)<1.e5;
}
static bool validObservation(const Observation& v) {
    if(!(std::abs(v.u)<1.e5 && std::abs(v.v)<1.e5 &&
         std::abs(v.x)<1.e4 && std::abs(v.y)<1.e4 && std::abs(v.z)<1.e4))return false;
    return v.range>.05 && v.range<1.e4 &&
        std::abs(squared(v.nx)+squared(v.ny)+squared(v.nz)-1.)<1.e-5;
}
static bool identical(const Observation& a,const Observation& b) {
    return a.x==b.x && a.y==b.y && a.z==b.z && a.nx==b.nx && a.ny==b.ny && a.nz==b.nz &&
        a.range==b.range;
}
}
struct Window::State {
    Filter seed;
    std::array<Frame,8> history{};
    int size=0,head=0;
    const Frame* cameras[maxCameras]{};
    Pose T[maxCameras]{};
    Edge links[maxCameras-1]{};
    int n=0,m=0;
    Landmark landmarks[maxDepths]{};
    Entry rows[maxDepths]{};
    static constexpr int bins=2048;
    int indices[bins]{};
    double H[dim][dim]{},g[dim]{},dx[dim]{};
    int start[maxCameras]{};
    void clearPackets() noexcept {size=head=0;}
    void push(const Frame& f) {
        history[head]=f;
        head=(head+1)%int(history.size());
        if(size<int(history.size()))++size;
    }
    int gather(const Frame& x) {
        n=0;
        for(int j=0;j<size && n<maxCameras-1;++j){
            const Frame& b=history[(head+int(history.size())-j-1)%int(history.size())];
            if(x.time<=b.time || x.time-b.time>Filter::age)break;
            Pose d=x.world.inverse()*b.world;
            if(cv::norm(d.t)>1.5)continue;
            Delta error=diff(d*b.raw,x.raw);
            if(cv::norm(part(error,0))>6.*rad || cv::norm(part(error,3))>.25)continue;
            cameras[n++]=&b;
        }
        std::reverse(cameras,cameras+n);
        cameras[n++]=&x;
        return n;
    }
    int index(const Observation& p,int frame,int& shared) {
        uint32_t slot=(p.id*2654435761u)>>21;
        for(int probes=0;probes<bins;probes++,slot=(slot+1)&(bins-1)) {
            const int j=indices[slot];
            if(j<0){
                if(m>=maxDepths)return -1;
                indices[slot]=m;
                landmarks[m]={p.id,-1,frame,&p,std::min(.10,.06*double(p.range)),0.,0.,0.};
                return m++;
            }
            auto& a=landmarks[j];
            if(a.id!=p.id)continue;
            if(a.lastFrame==frame || !identical(*a.ref,p))return -1;
            a.lastFrame=frame;
            if(frame==n-1)++shared;
            return j;
        }
        return -1;
    }
    bool prepare(int& shared) {
        std::fill_n(indices,bins,-1);
        shared=0;m=0;
        int row=0;
        for(int i=0;i<n;i++){
            const Frame& f=*cameras[i];
            T[i]=f.raw;
            if(i+1<n)links[i]=edge(f,*cameras[n-1]);
            start[i]=row;
            for(int j=0;j<f.obs.count;j++) {
                const auto& p=f.obs.features[j];
                const int q=index(p,i,shared);
                if(q<0 || row>=maxDepths)return false;
                auto& a=landmarks[q];auto& o=rows[row];
                o.local=q;o.base=6*i;o.next=a.first;a.first=row++;
            }
        }
        return true;
    }
    bool addImage(int i,double scale);
    void addTracking(int i);
    bool solve();
    void propose(Estimate& e,const Info& unit);
};
#include "WindowSystem.inc"
#include "WindowPublic.inc"
} // namespace atx::bundle
