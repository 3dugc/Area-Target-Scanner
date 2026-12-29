#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>
#include <limits>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif
namespace {
using byte=unsigned char;
struct Hit {int query=-1; float best=INFINITY, next=INFINITY;};
inline float hamming(const byte* a,const byte* b) {
#if defined(__aarch64__)
    const auto x=vcntq_u8(veorq_u8(vld1q_u8(a),vld1q_u8(b)));
    const auto y=vcntq_u8(veorq_u8(vld1q_u8(a+16),vld1q_u8(b+16)));
    return vaddlvq_u8(vaddq_u8(x,y));
#else
    int s=0;
    for(int j=0;j<32;++j)s+=__builtin_popcount(a[j]^b[j]);
    return float(s);
#endif
}
inline float l2(const float* a,const float* b) {
    float s0=0,s1=0,s2=0,s3=0;
    for(int j=0;j<128;j+=4){
        const float x=a[j]-b[j],y=a[j+1]-b[j+1],z=a[j+2]-b[j+2],w=a[j+3]-b[j+3];
        s0+=x*x;s1+=y*y;s2+=z*z;s3+=w*w;
    }
    return (s0+s1)+(s2+s3);
}
inline float l2q(const byte* a,const byte* b) {
#if defined(__aarch64__)
    uint32x4_t sum=vdupq_n_u32(0);
    for(int j=0;j<128;j+=16){
        const auto d=vabdq_u8(vld1q_u8(a+j),vld1q_u8(b+j));
        sum=vpadalq_u16(sum,vmull_u8(vget_low_u8(d),vget_low_u8(d)));
        sum=vpadalq_u16(sum,vmull_high_u8(d,d));
    }
    return float(vaddvq_u32(sum));
#else
    int s=0;for(int j=0;j<128;++j){int v=int(a[j])-b[j];s+=v*v;}return float(s);
#endif
}
}
extern "C" int local_pairs(int mode, int width, int height, double radius,
    const double* P, int n, const int* id,const float* xyz,const byte* map,
    int nq,const float* xy,const byte* desc,int* mapIdx,int* queryIdx,double* ratio) {
    if(mode<0||mode>2||n<0||n>400000||nq<0||nq>65535||width<1||height<1||
       width>8192||height>8192||!(radius>0&&radius<=512)||!P||!id||!xyz||!map||
       !xy||!desc||!mapIdx||!queryIdx||!ratio)return -1;
    try {
        constexpr int cell=32;
        const int cols=(width+cell-1)/cell,rows=(height+cell-1)/cell;
        const int bytes=mode==0?32:(mode==1?512:128);
        const float dmax=mode==0?64.f:mode==1?.55f*.55f:.55f*.55f*512.f*512.f;
        std::vector<std::vector<int>> grid(cols*rows);
        for(int j=0;j<nq;++j) {
            auto u=xy[2*j],v=xy[2*j+1];
            if(!(u>=0&&u<width&&v>=0&&v<height))continue;
            grid[int(v/cell)*cols+int(u/cell)].push_back(j);
        }
        int count=0;
        std::vector<float> reverse(nq);
        std::vector<Hit> hits;
        for(int first=0,end;first<n;first=end) {
            if(first>0&&id[first]<id[first-1])return -2;
            end=first+1;
            while(end<n&&id[end]==id[first])++end;
            std::fill(reverse.begin(),reverse.end(),INFINITY);
            hits.assign(end-first,Hit{});
            for(int i=first;i<end;++i) {
                auto project=[&](int j){return P[j]*xyz[3*i]+P[j+1]*xyz[3*i+1]+P[j+2]*xyz[3*i+2]+P[j+3];};
                double z=project(8);
                if(!(z>.2))continue;
                double x=project(0)/z,y=project(4)/z;
                if(!(x>-radius&&x<width+radius&&y>-radius&&y<height+radius))continue;
                const int xl=std::max(0,int((x-radius)/cell)),xr=std::min(cols-1,int((x+radius)/cell));
                const int yl=std::max(0,int((y-radius)/cell)),yr=std::min(rows-1,int((y+radius)/cell));
                auto& cur=hits[i-first];
                const auto* p=map+i*bytes;
                for(int r=yl;r<=yr;++r)for(int c=xl;c<=xr;++c)for(int j:grid[r*cols+c]){
                    const double dx=x-xy[2*j],dy=y-xy[2*j+1];
                    if(dx*dx+dy*dy>radius*radius)continue;
                    const auto* q=desc+j*bytes;
                    float d=mode==0?hamming(p,q):mode==2?l2q(p,q):
                        l2(reinterpret_cast<const float*>(p),reinterpret_cast<const float*>(q));
                    if(d<cur.best){cur.next=cur.best;cur.best=d;cur.query=j;}
                    else cur.next=std::min(cur.next,d);
                    reverse[j]=std::min(reverse[j],d);
                }
            }
            for(int i=first;i<end;++i) {
                const auto& m=hits[i-first];
                if(m.query<0||m.best>=dmax||!std::isfinite(m.next)||m.next<=0||m.best!=reverse[m.query])continue;
                double r=double(m.best)/m.next;
                if(mode)r=std::sqrt(r);
                if(r>=.90)continue;
                mapIdx[count]=i;queryIdx[count]=m.query;ratio[count]=r;++count;
            }
        }
        return count;
    } catch(...) {return -3;}
}
