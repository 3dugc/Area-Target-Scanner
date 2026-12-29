#include "OrbScratch.h"
#include <arm_neon.h>
#include "XRoute.h"
#include "Mix.h"
#include "Expand.h"
#include "Projected.h"
#include <opencv2/features.hpp>
#include <map>
extern "C" int local_pairs(int,int,int,double,const double*,int,const int*,const float*,const uint8_t*,
                           int,const float*,const uint8_t*,int*,int*,double*);
#include "incremental.h"
#include <opencv2/core.hpp>
#include <opencv2/geometry.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <limits>
#include <numeric>
#include <set>
#include <stdexcept>
#include <tuple>

namespace atx {
namespace {
using KMat=cv::Matx33d;
using V3=cv::Vec3d;
using Image=std::vector<cv::Point2f>;
using Object=std::vector<cv::Point3f>;
struct Pair {
    cv::Point2f xy;
    cv::Point3f xyz;
    int ref;
    float ratio, weight;
    int index=-1,feature=-1;
};
// Only [0,count) is initialized. Capacity still covers the entire map.
template<class T> struct Storage {
    std::unique_ptr<T[]> value;
    explicit Storage(int n):value(n?new T[n]:nullptr){}
    T* data(){return value.get();}
    const T* data() const{return value.get();}
    T& operator[](size_t j){return value[j];}
    const T& operator[](size_t j)const{return value[j];}
};
struct Buffer {
    Storage<int> q,m;
    Storage<float> score,nextQ,nextM;
    int count=0;
    explicit Buffer(int n):q(n),m(n),score(n),nextQ(n),nextM(n){}
};
struct Group {
    std::vector<Pair> pairs;
    std::vector<int> refs;
};
Group filter(const Buffer& raw,const float* xy,const float* xyz,const int* ids, size_t views=12, float minHeight=-std::numeric_limits<float>::infinity()) {
    Group group;
    auto& a=group.pairs;
    auto& ref=group.refs;
    std::vector<double> total;
    for(int i=0;i<raw.count;i++) {
        float s=raw.score[i];
        if(!(s>.60f))continue;
        float r=std::sqrt(std::max(0.f,1.f-s)/std::max(1e-7f,1.f-std::max(raw.nextQ[i],raw.nextM[i])));
        if(!(r<.975f))continue;
        if (xyz[3*raw.m[i]+1]<=minHeight)continue;
        int key=ids[raw.m[i]];
        const float w=(1.f-r)*(1.f-r)*std::max(.01f,s-.5f);
        if(key>=int(total.size()))total.resize(key+1);
        total[key]+=w;
        const float* t=xyz+3*raw.m[i];
        const float* p=xy+2*raw.q[i];
        a.push_back({{p[0],p[1]},{t[0],t[1],t[2]},key,r,w,raw.m[i],raw.q[i]});
    }
    ref.resize(total.size());
    std::iota(ref.begin(),ref.end(),0);
    const size_t top=std::min(views,ref.size());
    std::partial_sort(ref.begin(),ref.begin()+top,ref.end(),[&](int x,int y) {
        return total[x]!=total[y]?total[x]>total[y]:x<y;
    });
    ref.resize(top);
    a.erase(std::remove_if(a.begin(),a.end(),[&](const Pair& p){
        return std::find(ref.begin(),ref.end(),p.ref)==ref.end();
    }),a.end());
    std::stable_sort(a.begin(),a.end(),[](auto& x,auto& y){return x.weight>y.weight;});
    return group;
}

double sensitivity(const Object& points,const KMat& rot,const V3& t,const KMat& k) {
    // Sum the reprojection Jacobian normal matrix. The first three diagonal
    // entries of its inverse account for rotation including translation coupling.
    cv::Matx<double,6,6> info=cv::Matx<double,6,6>::zeros(),cov;
    for(auto& p:points) {
        V3 v=rot*V3(p.x,p.y,p.z)+t;
        double z=1./v[2],x=v[0]*z,y=v[1]*z;
        const double dx[]={-x*y,1+x*x,-y,z,0.,-x*z};
        const double dy[]={-1-y*y,x*y,x,0.,z,-y*z};
        for(int a=0;a<6;++a)for(int b=0;b<=a;++b)
            info(a,b)+=k(0,0)*dx[a]*(k(0,0)*dx[b])+k(1,1)*dy[a]*(k(1,1)*dy[b]);
    }
    for(int a=0;a<6;++a)for(int b=0;b<a;++b)info(b,a)=info(a,b);
    if(!cv::invert(info,cov,cv::DECOMP_CHOLESKY))return 1e9;
    double trace=cov(0,0)+cov(1,1)+cov(2,2);
    if(!(trace>0&&std::isfinite(trace)))return 1e9;
    return (5.*180./CV_PI)*std::sqrt(trace);
}

struct Support {
    std::vector<std::pair<double,int>> raw;
    std::vector<int> kept;
    Object object;
    Image image;
    double sum=0;
    bool gather(const Group& group,const KMat& k,const KMat& rot,const V3& t,double radius) {
        raw.clear();kept.clear();object.clear();image.clear();sum=0;
        for(int j=0;j<(int)group.pairs.size();++j) {
            const auto& a=group.pairs[j];
            V3 p=rot*V3(a.xyz.x,a.xyz.y,a.xyz.z)+t;
            if(!(p[2]>.05))continue;
            double u=(p[0]*k(0,0)+p[2]*k(0,2))/p[2]-a.xy.x;
            double v=(p[1]*k(1,1)+p[2]*k(1,2))/p[2]-a.xy.y;
            double error=u*u+v*v;
            if(error<radius*radius)raw.emplace_back(error,j);
        }
        if(raw.size()<12)return false;
        std::sort(raw.begin(),raw.end());
        for(auto [err,j]:raw) {
            const auto& a=group.pairs[j];
            bool newPoint=true;
            for(size_t l=0;l<kept.size();++l) {
                auto d=a.xy-image[l];auto w=a.xyz-object[l];
                if(d.x*d.x+d.y*d.y<36.f||(w.x*w.x+w.y*w.y)+w.z*w.z<.000025f) {
                    newPoint=false;break;
                }
            }
            if(!newPoint)continue;
            kept.push_back(j);sum+=err;image.emplace_back(a.xy);object.emplace_back(a.xyz);
            if(kept.size()==256)break;
        }
        return kept.size()>=12;
    }
};

Candidate evaluate(const Group& group,const KMat& k,int width,int height, int limit=10, std::vector<Candidate>* output=nullptr) {
    Candidate best;
    best.pairs=(int)group.pairs.size();
    if(best.pairs<10)return best;
    int trials=0;
    Support pass;
    for(int ref=-1;ref<std::min<int>(limit,group.refs.size());++ref) {
        Image q;Object m;
        std::set<std::pair<float,float>> seen;
        for(int j=0;j<best.pairs;++j) {
            const auto& a=group.pairs[j];
            if(ref==-1) {
                if(j==500||q.size()==112)break;
                if(!seen.emplace(a.xy.x,a.xy.y).second)continue;
            } else {
                if(q.size()==80)break;
                if(a.ref!=group.refs[ref])continue;
            }
            q.emplace_back(a.xy);m.emplace_back(a.xyz);
        }
        if(q.size()<6)continue;
        V3 r,t;
        KMat rot;
        cv::Mat in;
        if(!cv::solvePnPRansac(m,q,k,cv::noArray(),r,t,false,512,12.f,.995,in,cv::USAC_PROSAC)||in.total()<6)continue;
        ++trials;
        if(in.total()<10)continue;
        bool good=true;
        for(int rad:{18,13,10,9}) {
            cv::Rodrigues(r,rot);
            if(!pass.gather(group,k,rot,t,rad)) {good=false;break;}
            if(rad==9)break;
            if(rad==10 && !output)cv::Rodrigues(rot,r);
            if(!cv::solvePnP(pass.object,pass.image,k,cv::noArray(),r,t,true,cv::SOLVEPNP_ITERATIVE)) {good=false;break;}
        }
        if(!good)continue;
        Candidate c;c.seed=(int)in.total();c.pairs=best.pairs;c.n=(int)pass.kept.size();
        std::array<int,24> votes={};
        std::set<int> cells;
        std::vector<float> y;
        for(auto j:pass.kept) {
            const auto& f=group.pairs[j];
            int index=(int)(std::find(group.refs.begin(),group.refs.end(),f.ref)-group.refs.begin());
            ++votes.at(index);
            cells.insert(int(f.xy.x*4/width)+4*int(f.xy.y*4/height));
            c.quality+=f.ratio<.92f;c.strong+=f.ratio<.85f;
            y.push_back(f.xyz.y);
        }
        std::sort(votes.begin(),votes.end(),std::greater<int>());
        std::sort(y.begin(),y.end());
        float median=.5f*(y[(c.n-1)/2]+y[c.n/2]);
        for(auto v:y)c.off+=std::abs(v-median)>.15f;
        Image hull;cv::convexHull(pass.image,hull);
        double area=cv::contourArea(hull)/(double(width)*height);
        c.rms=std::sqrt(pass.sum/c.n);
        c.angle=sensitivity(pass.object,rot,t,k);
        for(int j=0;j<3;++j) {
            for(int l=0;l<3;++l)c.pose[j*4+l]=rot(j,l);
            c.pose[4*j+3]=t[j];
        }
        c.pose[15]=1.;
        c.accepted=c.n>=20&&votes[0]>=8&&votes[1]>=4&&c.quality>=12&&
            (c.strong>=4||(c.n>=40&&votes[2]>=4))&&area>=.035&&cells.size()>=4&&
            c.rms<=6&&c.angle<=1&&c.off>=8;
        if(std::tie(c.accepted,c.quality,c.n)>std::tie(best.accepted,best.quality,best.n))best=c;
        if(output) {
            if(c.angle<=1.)output->push_back(c);
        } else if(c.accepted&&c.quality>=40)break;
    }
    best.trials=trials;
    return best;
}
}
Route::Route(const std::string& path,bool compact,bool wider):wider_(wider) {
    static_assert(sizeof(float)==4&&sizeof(int)==4);
    struct File {
        int fd;
        ~File(){if(fd>=0)close(fd);}
    } file{open(path.c_str(),O_RDONLY|O_CLOEXEC)};
    struct stat st{};
    struct Header {char magic[8]; int n,dim;} header{};
    static_assert(sizeof(Header)==16);
    if(file.fd<0||fstat(file.fd,&st)||!S_ISREG(st.st_mode)||
       pread(file.fd,&header,16,0)!=16||std::memcmp(header.magic,"ATX64V1\0",8)||
       header.n<1||header.n>400000||header.dim!=64||st.st_size!=16+272*header.n)
        throw std::runtime_error("invalid XFeat map header or size");
    const int n=count_=header.n;
    if(compact) {
        // Read-only pages can be reclaimed under pressure. No private FP32 copy.
        const size_t bytes=st.st_size;
        void* p=mmap(nullptr,bytes,PROT_READ,MAP_PRIVATE,file.fd,0);
        if(p==MAP_FAILED)throw std::runtime_error("cannot map XFeat data");
        mapping_={p,[bytes](void* q){munmap(q,bytes);}};
        const char* base=static_cast<const char*>(p)+16;
        mapIds_=reinterpret_cast<const int*>(base);
        mapXYZ_=reinterpret_cast<const float*>(base+4*n);
        mapDesc_=reinterpret_cast<const float*>(base+16*n);
    } else {
        ids_.resize(n);xyz_.resize(3*n);descriptors_.resize(64*n);
        if(pread(file.fd,ids_.data(),4*n,16)!=4*n||
           pread(file.fd,xyz_.data(),12*n,16+4*n)!=12*n||
           pread(file.fd,descriptors_.data(),256*n,16+16*n)!=256*n)
            throw std::runtime_error("cannot read XFeat map");
        mapIds_=ids_.data();mapXYZ_=xyz_.data();mapDesc_=descriptors_.data();
    }
    if(mapIds_[0]<0||mapIds_[n-1]>1000000||!std::is_sorted(mapIds_,mapIds_+n))
        throw std::runtime_error("invalid reference IDs");
    for(int i=0;i<3*n;++i)if(!std::isfinite(mapXYZ_[i]))throw std::runtime_error("invalid map coordinate");
    // The map is Y-up. Exclude observations close to the lower decile.
    std::vector<float> levels(n);
    for(int i=0;i<n;++i)levels[i]=mapXYZ_[3*i+1];
    const int j=(n-1)/10;
    std::nth_element(levels.begin(),levels.begin()+j,levels.end());
    float low=levels[j];
    if (j+1<n)low+=(*std::min_element(levels.begin()+j+1,levels.end())-low)*(((n-1)%10)/10.f);
    minHeight_=low+.25f;
    for(int i=0;i<n;++i){
        float norm=0;
        for(int j=0;j<64;++j){float f=mapDesc_[i*64+j];norm+=f*f;}
        if(!(norm>.99f&&norm<1.01f))throw std::runtime_error("invalid map descriptor");
    }
}
#include "Expand.inc"
Response Route::estimate(const float* xy,const float* desc,int count,int width,int height,
                         double fx,double fy,double cx,double cy,bool allowDeferred,bool allowElevated,mix::Cache* stash,expand::Pool* extra) const {
    if(stash){stash->points.clear();stash->witness.clear();}
    if(count<0||count>1200||width<32||height<32||width>8192||height>8192||
       (count&&(!xy||!desc))||!(fx>0&&fy>0&&std::isfinite(fx+fy)&&std::isfinite(cx)&&std::isfinite(cy)))
        throw std::invalid_argument("invalid XFeat query");
    Response result;
    if(count<10)return result;
    for(int i=0;i<count;++i) {
        if(!(xy[2*i]>=0&&xy[2*i]<width&&xy[2*i+1]>=0&&xy[2*i+1]<height))
            throw std::invalid_argument("invalid XFeat image point");
        float norm=0;
        for(int j=0;j<64;++j) {auto v=desc[64*i+j]; norm+=v*v;}
        if(!(norm>.99f&&norm<1.01f))throw std::invalid_argument("invalid query descriptor");
    }
    const KMat k(fx,0,cx,0,fy,cy,0,0,1);
    const int n=count_,prefix=std::min(count,800);
    std::vector<float> best(n),second(n);
    auto run=[&](int start,int end,Buffer& out,const Buffer* previous)->Candidate {
        out.count=incremental_match_filtered(start,end-start,desc+start*64,n,mapDesc_,mapIds_,
          best.data(),second.data(),previous?previous->count:0,
          previous?previous->q.data():nullptr,previous?previous->m.data():nullptr,
          previous?previous->score.data():nullptr,previous?previous->nextQ.data():nullptr,
          out.q.data(),out.m.data(),out.score.data(),out.nextQ.data(),out.nextM.data(),mapping_?1:0);
        if(out.count<0)throw std::runtime_error("incremental_match failed");
        auto group=filter(out,xy,mapXYZ_,mapIds_);
        auto candidate=evaluate(group,k,width,height);
        if (stash && !start && (stash->force || !(candidate.accepted && candidate.angle<=.5))) {
            auto& buf=(candidate.n>=20 && candidate.seed>=10)?stash->points:stash->witness;
            buf.reserve(group.pairs.size());
            for(auto& p:group.pairs)buf.push_back({p.xy.x,p.xy.y,p.xyz.x,p.xyz.y,p.xyz.z,p.ratio,p.ref,p.index,p.feature});
        }
        return candidate;
    };
    Buffer a(n);
    auto& first=result.first;
    first=run(0,prefix,a,nullptr);
    result.retry=first.accepted?first.angle>.15:(wider_||(first.n>=12&&first.off>=4));
    Buffer b(0);
    if(result.retry) {
        if(count>prefix) {
            b=Buffer(n);result.second=run(prefix,count,b,&a);
        } else result.second=first;
    }
    for(auto* option:{&first,&result.second}) {
        if(!option->accepted||option->angle>.5||(result.accepted&&option->angle>=result.angle))continue;
        result.accepted=true;result.selected=option==&first?800:1200;
        result.angle=option->angle;result.inliers=option->n;
        std::copy_n(option->pose,16,result.pose);
    }
    if (allowDeferred && !result.accepted && std::max(first.n,result.second.n)<40 && (std::max(first.n,result.second.n)>=20 &&
                            std::max(first.quality,result.second.quality)>=8)) {
        // Reuse already-filterable matches. The caller still gives ORB priority.
        auto backup=[&](const Buffer& raw,int cap) {
            Candidate c=evaluate(filter(raw,xy,mapXYZ_,mapIds_,24),k,width,height,3);
            if (!c.accepted || c.angle>.5 || (result.accepted && c.angle>=result.angle))return;
            result.accepted=true;
            result.deferred=true;
            result.selected=cap;
            result.angle=c.angle;
            result.inliers=c.n;
            std::copy_n(c.pose,16,result.pose);
        };
        backup(a,800);
        if(result.retry && count>prefix)backup(b,1200);
    }
    if (allowElevated && !result.accepted && std::max(first.off,result.second.off)<8) {
        std::vector<Candidate> all;
        auto generate=[&](const Buffer& matches) {
            auto g=filter(matches,xy,mapXYZ_,mapIds_,12,minHeight_);
            evaluate(g,k,width,height,10,&all);
        };
        generate(a);
        if(result.retry && count>prefix)generate(b);
        std::stable_sort(all.begin(),all.end(),[](const Candidate& x,const Candidate& y) {
            if(x.n!=y.n)return x.n>y.n;
            return x.angle<y.angle;
        });
        auto center=[](const double* p) {
            return V3(-p[0]*p[3]-p[4]*p[7]-p[8]*p[11],
                      -p[1]*p[3]-p[5]*p[7]-p[9]*p[11],
                      -p[2]*p[3]-p[6]*p[7]-p[10]*p[11]);
        };
        for(const auto& proposal:all) {
            bool fresh=true;
            for(int j=0;j<result.proposals;++j) {
                const auto* p=result.guesses+16*j;
                const auto* q=proposal.pose;
                double trace=0;
                for(int l=0;l<12;++l)if(l%4!=3)trace+=p[l]*q[l];
                if(cv::norm(center(p)-center(q))<.03 && trace>1.+2.*std::cos(CV_PI/180.))fresh=false;
            }
            if(!fresh)continue;
            std::copy_n(proposal.pose,16,result.guesses+16*result.proposals);
            if (++result.proposals==3)break;
        }
    }
    if(extra)expand::candidates(*extra,a,b,xy,mapXYZ_,mapIds_,minHeight_,k,width,height,result);
    return result;
}
#include "Project.inc"
#include "Mix.inc"
} // namespace atx

#include "Robust.inc"
