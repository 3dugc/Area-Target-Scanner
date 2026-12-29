#include "OrbScratch.h"
#include "GuidedOrb.h"
#include <CommonCrypto/CommonDigest.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#if CV_VERSION_MAJOR >= 5
#include <opencv2/features.hpp>
#include <opencv2/geometry.hpp>
#else
#include <opencv2/features2d.hpp>
#include <opencv2/calib3d.hpp>
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <numeric>
#include <set>
#include <utility>
#include <vector>

extern "C" int local_pairs(int, int, int, double, const double*, int, const int*,
                           const float*, const uint8_t*, int, const float*, const uint8_t*,
                           int*, int*, double*);
namespace {
using KMat=cv::Matx33d;
using V3=cv::Vec3d;
using Image=std::vector<cv::Point2f>;
using Object=std::vector<cv::Point3f>;
using Result=std::array<double,24>;
struct DB {
    std::vector<int> ids;
    std::vector<float> xyz;
    std::vector<uint8_t> desc;
    // Exactly one storage owner. The original append path still owns its vectors.
    void* mapping=MAP_FAILED;
    size_t bytes=0;
    int mappedRows=0;
    ~DB(){if(mapping!=MAP_FAILED)munmap(mapping,bytes);}
    const int* idData() const {
        return mappedRows?reinterpret_cast<const int*>(static_cast<const uint8_t*>(mapping)+64):ids.data();
    }
    const float* xyzData() const {
        return mappedRows?reinterpret_cast<const float*>(idData()+mappedRows):xyz.data();
    }
    const uint8_t* descData() const {
        return mappedRows?reinterpret_cast<const uint8_t*>(xyzData()+3*mappedRows):desc.data();
    }
};
struct Pair {
    cv::Point2f xy;
    cv::Point3f xyz;
    int ref;
    double ratio;
};
struct Group {std::vector<Pair> pairs;};

// The same projection Jacobian and 6 px / 5 mm suppression as XRoute.cpp.
// The rotation trace of the inverted information matrix equals the squared
// norm of the first three columns of the inverse lower Cholesky factor.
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

KMat rotation(const double* a) {
    return KMat(a[0],a[1],a[2],a[4],a[5],a[6],a[8],a[9],a[10]);
}
bool validProposal(const double* a) {
    for(int i=0;i<16;i++)if(!std::isfinite(a[i]))return false;
    KMat r=rotation(a);
    return std::abs(a[12])+std::abs(a[13])+std::abs(a[14])+std::abs(a[15]-1)<1e-4 &&
           cv::norm(r.t()*r-KMat::eye())<1e-3 && cv::determinant(r)>0;
}

bool verify(const Group& g, const KMat& k, int w, int h, const double* prior, Result& out,FloorSupport* detail) {
    if(g.pairs.size()<10)return false;
    std::vector<int> order(g.pairs.size());
    std::iota(order.begin(),order.end(),0);
    std::stable_sort(order.begin(),order.end(),[&](int a,int b) {
        return g.pairs[a].ratio<g.pairs[b].ratio;
    });
    std::set<std::pair<float,float>> seen;
    Image image;
    Object xyz;
    for(int j:order) {
        const auto& p=g.pairs[j];
        if(!seen.emplace(p.xy.x,p.xy.y).second)continue;
        image.push_back(p.xy);xyz.push_back(p.xyz);
        if(image.size()==160)break;
    }
    if(image.size()<10)return false;
    int best=0;
    const KMat priorR=rotation(prior);
    const V3 priorT(prior[3],prior[7],prior[11]);
    for(int cap:{160,40}) {
        if(int(image.size())>cap) {image.resize(cap);xyz.resize(cap);}
        V3 r,t;
        KMat rot;
        cv::Mat in;
        if(!cv::solvePnPRansac(xyz,image,k,cv::noArray(),r,t,false,384,10.f,.99,in,cv::USAC_PROSAC) ||
           in.total()<6)continue;
        Support pass;
        bool ok=true;
        for(int step=0;step<4;step++) {
            cv::Rodrigues(r,rot);
            if(!pass.gather(g,k,rot,t,step==0?14.:10.)) {ok=false;break;}
            if(step<3&&!cv::solvePnP(pass.object,pass.image,k,cv::noArray(),r,t,true,cv::SOLVEPNP_ITERATIVE)) {
                ok=false;break;
            }
        }
        const int n=int(pass.kept.size());
        if(!ok||n<20||n<=best||in.total()<10)continue;
        std::map<int,int> votes;
        std::set<int> cells;
        int strong=0;
        for(auto j:pass.kept) {
            const auto& p=g.pairs[j];
            ++votes[p.ref];
            strong+=p.ratio<.75;
            cells.insert(int(p.xy.x*4/w)+4*int(p.xy.y*4/h));
        }
        if(strong<4 || cells.size()<4 ||
           std::count_if(votes.begin(),votes.end(),[](const auto& p){return p.second>=4;})<2)continue;
        Image hull;
        cv::convexHull(pass.image,hull);
        const double area=cv::contourArea(hull)/(double(w)*h);
        const double rms=std::sqrt(pass.sum/n);
        const double angle=sensitivity(pass.object,rot,t,k);
        const double shift=cv::norm(rot.t()*t-priorR.inv()*priorT);
        const KMat rel=priorR.t()*rot;
        const double turn=std::atan2(cv::norm(rel-rel.t())/std::sqrt(8.),(cv::trace(rel)-1.)*.5)*180./CV_PI;
        if(!(area>=.035 && rms<=6 && angle<=1 && shift<=.25 && turn<=5))continue;
        if(detail){
            FloorSupport diag{detail->level};
            std::set<int> refs;
            for(auto j:pass.kept) {
                const auto& p=g.pairs[j];
                if(p.xyz.y<=diag.level)continue;
                ++diag.high;diag.strong+=p.ratio<.75;refs.insert(p.ref);
            }
            diag.views=int(refs.size());*detail=diag;
        }
        best=n;
        out.fill(0.);
        for(int a=0;a<3;a++) {
            for(int b=0;b<3;b++)out[4*a+b]=rot(a,b);
            out[4*a+3]=t[a];
        }
        out[15]=1.;out[16]=n;out[17]=angle;out[18]=rms;out[19]=double(in.total());
        out[20]=strong;out[21]=shift;out[22]=turn;
    }
    return best>0 && out[17]<=.5;
}
} // namespace

extern "C" void* go_create(void) {
    try {return new DB();}catch(...){return nullptr;}
}
extern "C" void go_destroy(void* h) {delete static_cast<DB*>(h);}
extern "C" int go_map(void* handle,const char* path) {
    static_assert(sizeof(int)==4 && sizeof(float)==4);
    static_assert(__BYTE_ORDER__==__ORDER_LITTLE_ENDIAN__);
    if(!handle || !path || !*path)return -1;
    auto& db=*static_cast<DB*>(handle);
    if(db.mappedRows || !db.ids.empty())return -2;
    struct File {int fd;~File(){if(fd>=0)close(fd);}} f{open(path,O_RDONLY|O_CLOEXEC|O_NOFOLLOW|O_NONBLOCK)};
    struct stat st{};
    struct Header {
        char magic[8];
        uint32_t count,descriptorBytes;
        uint8_t reserved[16],sha[CC_SHA256_DIGEST_LENGTH];
    } hdr{};
    static_assert(sizeof(Header)==64);
    if(f.fd<0 || fstat(f.fd,&st) || !S_ISREG(st.st_mode) ||
       pread(f.fd,&hdr,sizeof(hdr),0)!=ssize_t(sizeof(hdr)))return -3;
    if(std::memcmp(hdr.magic,"ATGO1LE",8) || !hdr.count || hdr.count>400000 ||
       hdr.descriptorBytes!=32 || st.st_size!=64+48*off_t(hdr.count))return -4;
    for(auto b:hdr.reserved)if(b)return -4;
    const size_t bytes=static_cast<size_t>(st.st_size);
    void* map=mmap(nullptr,bytes,PROT_READ,MAP_PRIVATE,f.fd,0);
    if(map==MAP_FAILED)return -3;
    auto bad=[&](){munmap(map,bytes);return -4;};
    if(std::memcmp(map,&hdr,sizeof(hdr)))return bad();
    const auto* raw=static_cast<const uint8_t*>(map)+sizeof(hdr);
    unsigned char digest[CC_SHA256_DIGEST_LENGTH];
    CC_SHA256(raw,CC_LONG(bytes-sizeof(hdr)),digest);
    if(std::memcmp(hdr.sha,digest,sizeof(digest)))return bad();
    const auto* ids=reinterpret_cast<const int*>(raw);
    const auto* xyz=reinterpret_cast<const float*>(ids+hdr.count);
    if(ids[0]<0 || !std::is_sorted(ids,ids+hdr.count))return bad();
    for(uint32_t i=0;i<3*hdr.count;++i)if(!std::isfinite(xyz[i]))return bad();
    db.mapping=map;db.bytes=bytes;db.mappedRows=int(hdr.count);
    return db.mappedRows;
}
extern "C" int go_add(void* handle,int id,int count,const float* xyz,const uint8_t* desc) {
    if(!handle||id<0||count<0||count>400000||(count&&(!xyz||!desc)))return -1;
    auto& db=*static_cast<DB*>(handle);
    if(db.mappedRows)return -2;
    if(!count)return 1;
    if((!db.ids.empty()&&id<db.ids.back())||db.ids.size()+count>400000)return -2;
    for(int i=0;i<3*count;i++)if(!std::isfinite(xyz[i]))return -1;
    try {
        // Bounded growth in 8192-feature blocks. Reserve all before changing lengths.
        const size_t n=(db.ids.size()+count+8191)/8192*8192;
        db.ids.reserve(n);db.xyz.reserve(3*n);db.desc.reserve(32*n);
        db.ids.insert(db.ids.end(),count,id);
        db.xyz.insert(db.xyz.end(),xyz,xyz+3*count);
        db.desc.insert(db.desc.end(),desc,desc+32*count);
        return 1;
    } catch(...) {return -3;}
}
int go_cached(void* handle,const uint8_t* gray,int w,int h,double fx,double fy,
                         double cx,double cy,int n,const double* proposals,double* out,const atx::mix::Orb* orb,FloorSupport* detail) {
    if(!out)return -1;
    std::fill_n(out,24,0.);out[23]=-1.;
    if(!handle||!gray||w<1||w>8192||h<1||h>8192||n<0||n>3||(n&&!proposals)||
       !std::isfinite(fx)||!std::isfinite(fy)||!std::isfinite(cx)||!std::isfinite(cy)||
       fx<=0||fy<=0)return -1;
    if(!n)return 0;
    const DB& db=*static_cast<const DB*>(handle);
    const int count=db.mappedRows?db.mappedRows:int(db.ids.size());
    const auto* ids=db.idData();
    const auto* xyz=db.xyzData();
    const auto* packed=db.descData();
    if(!count)return -2;
    try {
        for(int i=0;i<n;i++)if(!validProposal(proposals+16*i))return -1;
        cv::Mat desc;
        std::vector<float> xy;
        if(orb) {
            if(!orb->xy || !orb->desc || orb->count<1 || orb->count>65535)return -3;
            if(orb->count<10)return 0;
            desc=cv::Mat(orb->count,32,CV_8UC1,const_cast<uint8_t*>(orb->desc));
        } else {
            atx_orb::Scope temporaryPyramid;
        cv::Mat enhanced;
            const cv::Mat input(h,w,CV_8UC1,const_cast<uint8_t*>(gray));
            cv::createCLAHE(2.,cv::Size(8,8))->apply(input,enhanced);
            std::vector<cv::KeyPoint> kp;
            cv::ORB::create(3000)->detectAndCompute(enhanced,cv::noArray(),kp,desc);
            if(kp.size()<10)return 0;
            if(!desc.isContinuous()||desc.rows!=int(kp.size())||desc.cols!=32||desc.type()!=CV_8U)return -3;
            xy.reserve(kp.size()*2);
            for(const auto& p:kp){xy.push_back(p.pt.x);xy.push_back(p.pt.y);}
        }
        const KMat k(fx,0,cx,0,fy,cy,0,0,1);
        std::vector<int> mi(count),qi(count);
        std::vector<double> ratio(count);
        for(int i=0;i<n;i++) {
            const double* guess=proposals+16*i;
            const cv::Matx34d proj=k*cv::Matx34d(guess);
            const int m=local_pairs(0,w,h,64.,proj.val,count,ids,xyz,
                                    packed,desc.rows,orb?orb->xy:xy.data(),desc.data,mi.data(),qi.data(),ratio.data());
            if(m<0||m>count)return -3;
            Group g;
            g.pairs.reserve(m);
            for(int j=0;j<m;j++) {
                const int a=2*qi[j],b=3*mi[j];
                const float* points=orb?orb->xy:xy.data();
                g.pairs.push_back({{points[a],points[a+1]},{xyz[b],xyz[b+1],xyz[b+2]},ids[mi[j]],ratio[j]});
            }
            Result fit{};
            if(!verify(g,k,w,h,guess,fit,detail))continue;
            fit[23]=i;
            std::copy(fit.begin(),fit.end(),out);
            return 1;
        }
        return 0;
    } catch(...) {return -3;}
}

extern "C" int go_query(void* handle,const uint8_t* gray,int w,int h,double fx,double fy,
                        double cx,double cy,int n,const double* proposals,double* out) {
    return go_cached(handle,gray,w,h,fx,fy,cx,cy,n,proposals,out,nullptr);
}
