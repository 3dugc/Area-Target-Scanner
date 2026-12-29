#pragma once
#include "ReferenceMesh.h"
#include "incremental.h"
#include <opencv2/geometry.hpp>

namespace atx::reference {
using Rotation = cv::Matx33d;
struct View {
    int id;
    Vec center;
    Rotation cameraFromWorld;
    cv::Vec4d k;
    int first, end;
};
struct Features {
    std::vector<View> views;
    std::vector<int> ids;
    std::vector<Point> points;
    std::vector<cv::Vec2f> pixels;
    std::vector<float> desc;
};
struct Edge {
    int a,b;
    float weight;
};
struct Stop {
    ATV7Cancelled callback;
    void *user;
    void check() const { Need(!callback || !callback(user), "cancelled"); }
};

// Mutual nearest neighbors, separately for every pair of reference views.
// Pair weights saturate at twelve observations so a repeated texture cannot
// dominate the map. Neither query images nor localization outputs enter here.
inline std::vector<Edge> link(const Features& m,const Stop& stop) {
    std::vector<Edge> pairs;
    constexpr int cap=896;
    std::vector<float> first(cap),second(cap),score(cap),nextQ(cap),nextM(cap);
    std::vector<int> qi(cap),mi(cap);
    for (size_t i=0; i<m.views.size(); ++i) {
        const auto& a=m.views[i];
        if (a.end==a.first) continue;
        for (size_t j=i+1; j<m.views.size(); ++j) {
            stop.check();
            const auto& b=m.views[j];
            if (b.end==b.first) continue;
            int n=incremental_match_filtered(0,a.end-a.first,m.desc.data()+64*a.first,
                b.end-b.first,m.desc.data()+64*b.first,m.ids.data()+b.first,
                first.data(),second.data(),0,nullptr,nullptr,nullptr,nullptr,
                qi.data(),mi.data(),score.data(),nextQ.data(),nextM.data(),1);
            Need(n>=0 && n<=cap,"map matching");
            const auto start=pairs.size();
            for (int k=0;k<n;++k) {
                float ratio=std::sqrt(std::max(0.f,1.f-score[k])/
                                      std::max(1.e-7f,1.f-std::max(nextQ[k],nextM[k])));
                if (score[k]<=.63f || ratio>=.91f) continue;
                const int x=a.first+qi[k], y=b.first+mi[k];
                if (cv::norm(m.points[x]-m.points[y])>=.35) continue;
                Need(pairs.size()<1000000,"too many map associations");
                pairs.push_back({x,y,std::clamp(4.f*(1.f-ratio),.3f,1.f)});
            }
            if (pairs.size()-start>12) {
                float discount=12.f/float(pairs.size()-start);
                for (size_t k=start;k<pairs.size();++k) pairs[k].weight*=discount;
            }
        }
    }
    return pairs;
}

struct Adjustment {
    Rotation R=Rotation::eye();
    Vec rotation=Vec::all(0.), shift=Vec::all(0.);
    static Vec clipped(Vec value,double limit) {
        double length=cv::norm(value);
        Need(std::isfinite(length),"nonfinite step");
        return length>limit ? value*(limit/length) : value;
    }
    void apply(const double *dx) {
        Rotation step;
        cv::Rodrigues(Vec(dx),step);
        cv::Rodrigues(step*R,rotation);
        rotation=clipped(rotation,3.*CV_PI/180.);
        cv::Rodrigues(rotation,R);
        shift=clipped(shift+Vec(dx+3),.12);
    }
};

// Each residual touches only two 6-DoF blocks. The bounded dense normal
// system is at most 768 x 768; no full observation Jacobian is allocated.
inline void accumulate(const Features& f,const std::vector<int>& slots,
        const std::vector<Adjustment>& state,int src,int dst,double confidence,
        double scale,cv::Mat& H,cv::Mat& rhs) {
    const int i=slots[f.ids[src]], j=slots[f.ids[dst]];
    const auto& a=f.views[i];
    const auto& b=f.views[j];
    const Vec p=state[i].R*(Vec(f.points[src])-a.center);
    const Vec offset=p+((a.center+state[i].shift)-(b.center+state[j].shift));
    const Rotation Q=b.cameraFromWorld*state[j].R.t();
    const Vec u=Q*offset;
    if (u[2]<=.15) return;
    double r2=0.,err[2];
    for (int k=0;k<2;++k) {
        err[k]=b.k[k]*(u[k]/u[2])+b.k[k+2]-f.pixels[dst][k];
        r2+=err[k]*err[k];
    }
    const double weight=confidence/(64.*(1.+r2/(scale*scale)));
    int col[12];
    for (int k=0;k<6;++k) { col[k]=6*i+k; col[6+k]=6*j+k; }
    for (int axis=0;axis<2;++axis) {
        Vec slope;
        for (int k=0;k<3;++k)
            slope[k]=b.k[axis]/u[2]*(Q(axis,k)-u[axis]/u[2]*Q(2,k));
        Vec left=p.cross(slope),right=-offset.cross(slope);
        double row[12];
        for (int k=0;k<3;++k) {
            row[k]=left[k]; row[k+3]=slope[k];
            row[k+6]=right[k]; row[k+9]=-slope[k];
        }
        for (int a0=0;a0<12;++a0) {
            const double w=weight*row[a0];
            rhs.ptr<double>()[col[a0]]-=w*err[axis];
            auto h=H.ptr<double>(col[a0]);
            for (int b0=0;b0<12;++b0) h[col[b0]]+=w*row[b0];
        }
    }
}

// W09A: pin rotation to 0.2 degrees and translation to 7.5 mm, then
// retain 75% of the solved displacement for query-side reprojection.
inline refinement::Table fit(const Features& f,const std::vector<Edge>& edges,
                             int count,const Stop& stop) {
    std::vector<Adjustment> state(f.views.size());
    std::vector<int> slots(count,-1);
    const int n=int(f.views.size());
    for (int i=0;i<n;++i) slots[f.views[i].id]=i;
    const double angle=(.2*CV_PI/180.), length=.0075;
    for (double scale:{32.,20.,14.,10.,8.,8.}) {
        stop.check();
        cv::Mat H=cv::Mat::zeros(6*n,6*n,CV_64F),rhs(6*n,1,CV_64F);
        for (int i=0;i<n;++i) for (int k=0;k<6;++k) {
            double prior=k<3 ? 1./(angle*angle) : 1./(length*length);
            H.at<double>(6*i+k,6*i+k)=prior;
            rhs.at<double>(6*i+k,0)=-prior*(k<3 ? state[i].rotation[k] : state[i].shift[k-3]);
        }
        for (bool reverse:{false,true}) {
            for (size_t k=0;k<edges.size();++k) {
                if ((k&2047)==0) stop.check();
                const auto& e=edges[k];
                accumulate(f,slots,state,reverse ? e.b : e.a,reverse ? e.a : e.b,e.weight,scale,H,rhs);
            }
        }
        cv::Mat dx;
        Need(cv::solve(H,rhs,dx,cv::DECOMP_CHOLESKY),"reference fit");
        for (int i=0;i<n;++i) state[i].apply(dx.ptr<double>()+6*i);
    }
    refinement::Delta identity{1,0,0,0,1,0,0,0,1,0,0,0,0,0,0};
    refinement::Table result(count,identity);
    for (int i=0;i<n;++i) {
        auto& row=result[f.views[i].id];
        Rotation r;
        cv::Rodrigues(state[i].rotation*.75,r);
        std::copy_n(r.val,9,row.begin());
        for (int k=0;k<3;++k) {
            row[9+k]=f.views[i].center[k];
            row[12+k]=.75*state[i].shift[k];
        }
        Need(refinement::usable(row),"invalid map correction");
    }
    return result;
}
} // namespace atx::reference
