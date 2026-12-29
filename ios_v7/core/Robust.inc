#include "Robust.h"
namespace atx::robust {
namespace {
using Vec=cv::Vec3d;
using Mat=cv::Matx33d;
using Info=cv::Matx<double,6,6>;
using Step=cv::Vec<double,6>;
struct Observation {
    const mix::Pair* p;
    double initial;
};
inline bool same(const mix::Pair& a,const mix::Pair& b){return a.x==b.x&&a.y==b.y;}
}
Result polish(const mix::Cache& cache,const double* source,double fx,double fy,double cx,double cy) {
    Result answer;
    const auto& data=cache.points.empty()?cache.witness:cache.points;
    if(!source || data.empty())return answer;
    answer.reason=1;
    const Mat seed(source[0],source[1],source[2],source[4],source[5],source[6],source[8],source[9],source[10]);
    const Vec t0(source[3],source[7],source[11]);
    Mat R=seed;Vec t=t0;
    auto point=[&](const mix::Pair& p) {return R*Vec(p.X,p.Y,p.Z)+t;};
    auto square=[](double x){return x*x;};
    auto error=[&](const mix::Pair& p){
        Vec z=point(p);
        if(!(z[2]>.05))return 1e10;
        return square(double(p.x)-fx*(z[0]/z[2])-cx)+square(double(p.y)-fy*(z[1]/z[2])-cy);
    };
    std::vector<Observation> obs;obs.reserve(data.size());
    int first=-1;bool multi=false;
    for(const auto& p:data){
        double ds=error(p); if(!(ds<4096.))continue;
        obs.push_back({&p,ds});
        if(ds<324.){
            if(first<0)first=p.ref;
            else if(first!=p.ref)multi=true;
        }
    }
    if(!multi || obs.size()<20)return answer;
    std::sort(obs.begin(),obs.end(),[](const Observation& a,const Observation& b){
        return std::tie(a.p->x,a.p->y,a.p->ref)<std::tie(b.p->x,b.p->y,b.p->ref);
    });
    const mix::Pair* prev=nullptr;
    for(const auto& v:obs)if(v.initial<324. && (!prev||!same(*prev,*v.p))){
        ++answer.observations;prev=v.p;
    }
    if(answer.observations<20)return answer;
    answer.reason=2;
    Info H;
    for(double scale:{12.,10.,8.,7.,6.,6.}) {
        H=Info::zeros();Step rhs=Step::all(0.);
        for(const auto& observation:obs) {
            const auto& p=*observation.p;Vec v=point(p);
            if(!(v[2]>.05))continue;
            double z=1./v[2],x=v[0]*z,y=v[1]*z;
            double u=double(p.x)-fx*x-cx,m=double(p.y)-fy*y-cy;
            double e=u*u+m*m; if(!(e<=4096.))continue;
            double a=1+e/(scale*scale),weight=1./(a*std::sqrt(a));
            double dx[]={-x*y,1+x*x,-y,z,0.,-x*z};
            double dy[]={-1-y*y,x*y,x,0.,z,-y*z};
            for(int i=0;i<6;++i){dx[i]*=fx;dy[i]*=fy;}
            for(int i=0;i<6;++i){
                double w0=dx[i]*weight,w1=dy[i]*weight;
                for(int j=0;j<=i;++j)H(i,j)+=w0*dx[j]+w1*dy[j];
                rhs[i]+=w0*u+w1*m;
            }
        }
        for(int i=0;i<6;++i)for(int j=0;j<i;++j)H(j,i)=H(i,j);
        Step delta;
        if(!cv::solve(H,rhs,delta,cv::DECOMP_CHOLESKY) || !(delta.dot(delta)<=.09))return answer;
        Mat update;cv::Rodrigues(Vec(delta[0],delta[1],delta[2]),update);
        R=update*R;t=update*t+Vec(delta[3],delta[4],delta[5]);
    }
    Info inv;
    if(!cv::invert(H,inv,cv::DECOMP_CHOLESKY))return answer;
    answer.angle=5.*180./CV_PI*std::sqrt(inv(0,0)+inv(1,1)+inv(2,2));
    const Mat change=R*seed.t();
    answer.shift=cv::norm(t-change*t0);
    answer.turn=std::acos(std::clamp((cv::trace(change)-1.)*.5,-1.,1.))*180./CV_PI;
    if(!std::isfinite(answer.shift+answer.turn+answer.angle))return answer;
    if(answer.shift>.40 || answer.turn>9.){answer.reason=3;return answer;}
    for(size_t i=0;i<obs.size();) {
        const auto& key=*obs[i].p;
        double w0=0,w1=0;bool before=false,after=false;
        do {
            const double a=obs[i].initial/81.,b=error(*obs[i].p)/81.;
            before|=a<1.;after|=b<1.;
            w0+=1./((1+a)*std::sqrt(1+a));
            w1+=1./((1+b)*std::sqrt(1+b));
            ++i;
        } while(i<obs.size()&&same(key,*obs[i].p));
        answer.before+=before;answer.after+=after;
        answer.prior+=std::min(1.,w0);answer.score+=std::min(1.,w1);
    }
    if((answer.shift>.15||answer.turn>4.) &&
       (answer.after<50||answer.after<answer.before||answer.score<answer.prior*1.04||answer.angle>.6)){
        answer.reason=4;return answer;
    }
    answer.reason=5;
    for(int i=0;i<3;i++){
        for(int j=0;j<3;j++)answer.pose[4*i+j]=R(i,j);
        answer.pose[4*i+3]=t[i];
    }
    answer.pose[15]=1.;
    return answer;
}
}
namespace atx::robust {
// Information in a left perturbation of the optical camera [radians, metres].
// One vote per measured pixel across all map views. No odometry is used here.
static bool unitCovariance(const mix::Cache& cache,const double* pose,double fx,double fy,double cx,double cy,double* result) {
    const auto& data=cache.points.empty()?cache.witness:cache.points;
    if(!pose || data.size()<20)return false;
    const Mat R(pose[0],pose[1],pose[2],pose[4],pose[5],pose[6],pose[8],pose[9],pose[10]);
    const Vec t(pose[3],pose[7],pose[11]);
    std::vector<Observation> obs;
    obs.reserve(data.size());
    int first=-1;bool multi=false;
    for(const auto& v:data) {
        const Vec p=R*Vec(v.X,v.Y,v.Z)+t;
        if(!(p[2]>.05))continue;
        const double u=v.x-fx*p[0]/p[2]-cx, r=v.y-fy*p[1]/p[2]-cy;
        double sq=u*u+r*r;
        if(!(sq<4096.))continue;
        if(sq<324.){
            if(first<0)first=v.ref;
            else if(v.ref!=first)multi=true;
        }
        obs.push_back({&v,sq});
    }
    if(!multi || obs.size()<20)return false;
    std::sort(obs.begin(),obs.end(),[](const Observation& a,const Observation& b){
        return std::tie(a.p->x,a.p->y,a.p->ref)<std::tie(b.p->x,b.p->y,b.p->ref);
    });
    Info H=Info::zeros();
    int count=0;
    for(size_t i=0;i<obs.size();){
        const auto& key=*obs[i].p;size_t end=i;
        bool close=false;double sum=0;
        do{
            auto& v=obs[end++];
            close|=v.initial<324.;
            double w=1.+v.initial/36.;
            v.initial=1./(w*std::sqrt(w));sum+=v.initial;
        }while(end<obs.size()&&same(key,*obs[end].p));
        count+=close;
        sum=std::max(1.,sum);
        for(;i<end;i++){
            const auto& v=*obs[i].p;
            Vec p=R*Vec(v.X,v.Y,v.Z)+t;
            const double z=1./p[2],x=p[0]*z,y=p[1]*z;
            const double a[6]={-x*y,1+x*x,-y,z,0.,-x*z};
            const double b[6]={-1-y*y,x*y,x,0.,z,-y*z};
            const double weight=obs[i].initial/sum;
            for(int j=0;j<6;++j)for(int k=0;k<=j;++k)
                H(j,k)+=weight*(fx*fx*(a[j]*a[k])+fy*fy*(b[j]*b[k]));
        }
    }
    if(count<20)return false;
    for(int j=0;j<6;++j)for(int k=0;k<j;++k)H(k,j)=H(j,k);
    Info inv;
    if(!cv::invert(H,inv,cv::DECOMP_CHOLESKY))return false;
    if(!(cv::norm(H)*cv::norm(inv)<1.e8))return false;
    for(int j=0;j<6;++j)for(int k=0;k<6;++k)result[6*j+k]=.5*(inv(j,k)+inv(k,j));
    return true;
}
}

namespace atx::robust {

static void adjust(Fits& result,const refinement::Table* corrections,
                   const mix::Cache& input,const double* seed,const Result& old,bool local,
                   double fx,double fy,double cx,double cy) {
    if(!corrections || corrections->empty() || old.reason!=5 || !seed)return;
    const auto& pairs=input.points.empty()?input.witness:input.points;
    result.check=1;
    if(pairs.empty()||pairs.size()>8192)return;
    mix::Cache mapped;
    mapped.points.reserve(pairs.size());
    for(auto p:pairs) {
        if(!refinement::point(*corrections,p.ref,p.X,p.Y,p.Z))return;
        mapped.points.push_back(p);
    }
    result.check=2;
    auto v=polish(mapped,seed,fx,fy,cx,cy);
    if(v.reason!=5 || (local&&(v.angle>.4||v.shift>.15||v.turn>6.)))return;
    result.check=3;
    if(!(old.score>=0. && v.score>=0.)||!std::isfinite(v.score+old.score))return;
    double fade=1.;
#if ATX_SOFT_CORRECTION
    const double n=double(old.after-v.after)/std::sqrt(double(std::max(1,old.after)));
    const double support=(old.score-v.score)/std::sqrt(std::max(1.,old.score));
    fade=1./(1.+std::max({0.,n,support}));
#else
    if(v.after<old.after || v.score<old.score)return;
#endif
    auto R=[](const double* a){return Mat(a[0],a[1],a[2],a[4],a[5],a[6],a[8],a[9],a[10]);};
    auto t=[](const double* v){return Vec(v[3],v[7],v[11]);};
    Mat A=R(old.pose),B=R(v.pose);
    Vec p=-(A.t()*t(old.pose)),q=-(B.t()*t(v.pose));
    Vec omega;cv::Rodrigues(B*A.t(),omega);
    result.shift=cv::norm(p-q);result.deg=cv::norm(omega)*180./CV_PI;
    result.check=4;
    if(!(result.shift<=.10 && result.deg<=3.))return;
    const double w=std::min(fade,1./std::max({1.,result.shift/.05,result.deg/1.5}));
    if(!(w>0. && w<=1.))return;
    if(w==1.) {
        std::copy(v.pose,v.pose+16,result.updated);
        for(double x:result.updated)if(!std::isfinite(x))return;
        result.check=5;
        return;
    }
    Mat step;cv::Rodrigues(omega*w,step);
    Mat rotation=step*A;
    Vec offset=-(rotation*(p*(1.-w)+q*w));
    for(int i=0;i<3;i++){
        for(int j=0;j<3;j++)result.updated[i*4+j]=rotation(i,j);
        result.updated[i*4+3]=offset[i];
    }
    result.updated[15]=1.;
    for(double x:result.updated)if(!std::isfinite(x))return;
    result.check=5;
}
// One spatially ranked observation per query feature. No map lookup or copy of descriptor data.
static void collect(Fits& result,const refinement::Table* table,const mix::Cache& raw,const Result& old,
                    double fx,double fy,double cx,double cy) {
    using namespace atx::bundle;
    if(!table||table->empty()||old.reason!=5||!result.haveCov)return;
    const auto& data=raw.points.empty()?raw.witness:raw.points;
    if(data.size()<16 || data.size()>8192)return;
    const double* accepted=result.check==5?result.updated:old.pose;
    auto error=[&](const double *r,const mix::Pair& p,double x,double y,double z) {
        const double d=r[8]*x+r[9]*y+r[10]*z+r[11];
        if(!(d>.10))return 1.e20;
        const double u=fx*((r[0]*x+r[1]*y+r[2]*z+r[3])/d)+cx-p.x;
        const double v=fy*((r[4]*x+r[5]*y+r[6]*z+r[7])/d)+cy-p.y;
        return u*u+v*v;
    };
    struct Ranked {double score;int index,cell,priority,row;};
    std::array<Ranked,1200> rank{};
    int count=0;
    for(int i=0;i<int(data.size());i++) {
        const auto& p=data[i];if(p.mapRow<0||p.feature<0||p.feature>=1200||!std::isfinite(p.ratio))return;
        const double r=error(old.pose,p,p.X,p.Y,p.Z);
        if(!(r<576.))continue;
        float x=p.X,y=p.Y,z=p.Z;
        if(!refinement::point(*table,p.ref,x,y,z))return;
        if(!(error(accepted,p,x,y,z)<2304.))continue;
        const double e=error(accepted,p,x,y,z);
        if(!(p.x>=-1 && p.y>=-1 && p.x<1921 && p.y<1441))continue;
        const double value=(.04+std::max(0.,1.-p.ratio))/(1.+e/144.);
        auto& v=rank[p.feature];
        if(value>v.score || (value==v.score && p.mapRow<v.row))
            v=Ranked{value,i,int(p.x)/160+16*(int(p.y)/160),0,p.mapRow};
    }
    for(int i=0;i<1200;++i)if(rank[i].score>0){if(count!=i)rank[count]=rank[i];++count;}
    if(count<16)return;
    auto better=[](const Ranked& a,const Ranked& b){
        return a.score!=b.score?a.score>b.score:a.row<b.row;
    };
    std::sort(rank.begin(),rank.begin()+count,[&](const Ranked& a,const Ranked& b){
        return a.cell!=b.cell?a.cell<b.cell:better(a,b);
    });
    for(int i=1;i<count;i++)if(rank[i].cell==rank[i-1].cell)rank[i].priority=rank[i-1].priority+1;
    const int n=std::min(capacity,count);
    std::partial_sort(rank.begin(),rank.begin()+n,rank.begin()+count,[&](const Ranked& a,const Ranked& b){
        return a.priority!=b.priority?a.priority<b.priority:better(a,b);
    });
    for(int i=0;i<n;++i) {
        auto& s=result.packet.features[i];const auto& p=data[rank[i].index];
        float x=p.X,y=p.Y,z=p.Z;
        if(!refinement::point(*table,p.ref,x,y,z))return;
        const auto& tr=(*table)[p.ref];
        const double a=x-(tr[9]+tr[12]),b=y-(tr[10]+tr[13]),c=z-(tr[11]+tr[14]);
        const double length=std::sqrt(a*a+b*b+c*c);
        if(!(length>.05 && std::isfinite(length)))return;
        s={uint32_t(p.mapRow),p.x,p.y,x,y,z,float(a/length),float(b/length),float(c/length),float(length)};
    }
    result.packet.count=n;
}

Fits optimize(const Route& route,const mix::Cache& cache,const double* source,bool local,
              const float* xy,const float* desc,int count,int w,int h,
              double fx,double fy,double cx,double cy,const refinement::Table* enabled){
    Fits out;
    out.primary=polish(cache,source,fx,fy,cx,cy);
    if(local && out.primary.angle>=.15){
        const double* pose=out.primary.reason==5?out.primary.pose:source;
        mix::Cache projected;
        route.project(xy,desc,count,w,h,fx,fy,cx,cy,pose,64,&projected);
        out.feedback=polish(projected,pose,fx,fy,cx,cy);
        Result& f=out.feedback;
        if(f.reason==5 && (f.shift>.15 || f.turn>6. || f.angle>.4))f.reason=6;
        if(f.reason==5){
            out.haveCov=unitCovariance(projected,f.pose,fx,fy,cx,cy,out.unit);
            adjust(out,enabled,projected,pose,f,true,fx,fy,cx,cy);
            collect(out,enabled,projected,f,fx,fy,cx,cy);
            return out;
        }
    }
    const double* measured=out.primary.reason==5?out.primary.pose:source;
    out.haveCov=unitCovariance(cache,measured,fx,fy,cx,cy,out.unit);
    adjust(out,enabled,cache,source,out.primary,false,fx,fy,cx,cy);
    collect(out,enabled,cache,out.primary,fx,fy,cx,cy);
    return out;
}
}
