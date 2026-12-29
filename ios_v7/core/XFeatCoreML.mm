#include "XFeatCoreML.h"
#include <opencv2/imgproc.hpp>
#import <Foundation/Foundation.h>
#import <CoreML/CoreML.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
constexpr int W=640,H=480,U=W/8,V=H/8,T=U*V;
thread_local std::string errorText;
using Clock=std::chrono::steady_clock;
double ms(Clock::time_point a,Clock::time_point b){return std::chrono::duration<double,std::milli>(b-a).count();}
struct Peak {float weight,gx,gy; int index;};
struct Context {
    __strong MLModel* model=nil;
    __strong MLMultiArray* input=nil;
    __strong MLDictionaryFeatureProvider* provider=nil;
#ifdef XFEAT_OUTPUT_BACKING
    __strong MLPredictionOptions* options=nil;
#endif
    // At most 8 new rows and four rows of context are needed for 5x5 NMS.
    std::array<float,W*16> score;
    std::vector<Peak> peaks;
};
struct Grid {
    const float* base;
    NSInteger c,y,x;
    Grid(MLMultiArray* a,int channels){
        if(!a || a.dataType!=MLMultiArrayDataTypeFloat32 ||
           ![a.shape isEqualToArray:@[@1,@(channels),@(V),@(U)]])
            throw std::runtime_error("Core ML tensor type or shape mismatch");
        base=static_cast<const float*>(a.dataPointer);
        c=a.strides[1].integerValue;y=a.strides[2].integerValue;x=a.strides[3].integerValue;
    }
    float sample(int i,int j) const {
        return (unsigned(i)<U && unsigned(j)<V)?base[i*x+j*y]:0.f;
    }
};
void norm(float* d){
    float sum=0;
    for(int k=0;k<64;++k)sum+=d[k]*d[k];
    float scale=1.f/std::max(1e-12f,std::sqrt(sum));
    for(int k=0;k<64;++k)d[k]*=scale;
}
float bilinear(const Grid& g,float x,float y){
    int i=int(std::floor(x)),j=int(std::floor(y));
    float dx=x-i,dy=y-j;
    return (1-dy)*((1-dx)*g.sample(i,j)+dx*g.sample(i+1,j))
         + dy*((1-dx)*g.sample(i,j+1)+dx*g.sample(i+1,j+1));
}
// PyTorch grid_sample uses the cubic convolution kernel with alpha = -0.75.
std::array<float,4> coeff(float t){
    auto near=[](float x){return ((1.25f*x-2.25f)*x)*x+1.f;};
    auto far=[](float x){return ((-.75f*x+3.75f)*x-6.f)*x+3.f;};
    return {far(1+t),near(t),near(1-t),far(2-t)};
}
void sample(const float* features,float gx,float gy,float* out){
    int ix=int(std::floor(gx)),iy=int(std::floor(gy));
    auto wx=coeff(gx-ix),wy=coeff(gy-iy);
    std::fill_n(out,64,0.f);
    for(int y=0;y<4;++y){
        int row=iy+y-1;
        if(unsigned(row)>=V)continue;
        float acc[64]={};
        for(int x=0;x<4;++x){
            int col=ix+x-1;
            if(unsigned(col)>=U)continue;
            const float* src=features+(row*U+col)*64;
            for(int k=0;k<64;++k)acc[k]+=src[k]*wx[x];
        }
        for(int k=0;k<64;++k)out[k]+=acc[k]*wy[y];
    }
    norm(out);
}
int decode(Context& ctx,const Grid& feat,const Grid& logits,const Grid& reliability,
           int width,int height,int cap,float* xy,float* desc,float* dense){
    auto& h=ctx.score;
    auto& p=ctx.peaks;
    p.clear();
    for(int block=0;block<V;++block){
      for(int x=0;x<U;++x){
        int y=block;
        float z[65],peak=-INFINITY;
        const float* l=logits.base+y*logits.y+x*logits.x;
        const float* f=feat.base+y*feat.y+x*feat.x;
        float* v=dense+64*(y*U+x);
        for(int k=0;k<64;++k)v[k]=f[k*feat.c];
        norm(v);
        for(int k=0;k<65;++k){z[k]=l[k*logits.c];peak=std::max(peak,z[k]);}
        float sum=0;
        for(auto& a:z){a=std::exp(a-peak);sum+=a;}
        if(!std::isfinite(sum)||sum<=0)throw std::runtime_error("invalid keypoint logits");
        for(int k=0;k<64;++k)h[((8*y+(k>>3))&15)*W+8*x+(k&7)]=z[k]/sum;
      }
      // Delay the last two rows until the following block is available.
      int end=block==V-1 ? H : (block+1)*8-2;
      for(int y=std::max(0,block*8-2);y<end;++y)for(int x=0;x<W;++x){
        float s=h[(y&15)*W+x];
        if(s<=.05f)continue;
        bool win=true;
        for(int j=std::max(0,y-2);win && j<=std::min(H-1,y+2);++j)
            for(int i=std::max(0,x-2);i<=std::min(W-1,x+2);++i)
                if(h[(j&15)*W+i]>s){win=false;break;}
        if(!win)continue;
        // The original grid uses 2/(W-1) but samples with align_corners=false.
        float gx=((x*(2.f/(W-1))-1.f+1.f)*U-1.f)*.5f;
        float gy=((y*(2.f/(H-1))-1.f+1.f)*V-1.f)*.5f;
        float weight=s*bilinear(reliability,gx,gy);
        if(!std::isfinite(weight))throw std::runtime_error("invalid reliability");
        p.push_back({weight,gx,gy,y*W+x});
      }
    }
    int count=std::min(cap,int(p.size()));
    std::partial_sort(p.begin(),p.begin()+count,p.end(),[](const Peak& a,const Peak& b){
        return a.weight==b.weight?a.index<b.index:a.weight>b.weight;
    });
    for(int i=0;i<count;++i){
        const Peak& a=p[i];
        xy[2*i]=((a.index%W)+.5f)*(float(width)/W)-.5f;
        xy[2*i+1]=((a.index/W)+.5f)*(float(height)/H)-.5f;
        sample(dense,a.gx,a.gy,desc+64*i);
    }
    return count;
}
void fail(NSError* error,const char* fallback){
    const char* text=error.localizedDescription.UTF8String;
    throw std::runtime_error(text?text:fallback);
}
}
const char* XFeatCoreMLError(void){return errorText.c_str();}
void XFeatCoreMLDestroy(void* model){@autoreleasepool {delete static_cast<Context*>(model);}}
void* XFeatCoreMLCreate(const char* path,int cpuOnly){
    @autoreleasepool {
        errorText.clear();
        try {
            if(!path || !*path)throw std::runtime_error("missing Core ML model path");
            auto ctx=std::make_unique<Context>();
            NSError* err=nil;
            NSString* string=[NSString stringWithUTF8String:path];
            if(!string)throw std::runtime_error("invalid UTF-8 model path");
            NSURL* url=[NSURL fileURLWithPath:string];
            bool temporary=![url.pathExtension isEqualToString:@"mlmodelc"];
            if(temporary)url=[MLModel compileModelAtURL:url error:&err];
            if(!url)fail(err,"model compilation failed");
            MLModelConfiguration* config=[[MLModelConfiguration alloc] init];
            config.computeUnits=cpuOnly?MLComputeUnitsCPUOnly:MLComputeUnitsAll;
            ctx->model=[MLModel modelWithContentsOfURL:url configuration:config error:&err];
            if(temporary)[[NSFileManager defaultManager] removeItemAtURL:url error:nil];
            if(!ctx->model)fail(err,"model load failed");
            ctx->input=[[MLMultiArray alloc] initWithShape:@[@1,@1,@(H),@(W)] dataType:MLMultiArrayDataTypeFloat32 error:&err];
            if(!ctx->input)fail(err,"input allocation failed");
            ctx->provider=[[MLDictionaryFeatureProvider alloc] initWithDictionary:@{@"gray":ctx->input} error:&err];
            if(!ctx->provider)fail(err,"feature provider failed");
            if(ctx->input.strides[3].integerValue!=1 || ctx->input.strides[2].integerValue!=W)
                throw std::runtime_error("expected contiguous Core ML input");
#ifdef XFEAT_OUTPUT_BACKING
            if(@available(iOS 16,macOS 11,*)){
                auto tensor=[&](int channels) {
                    NSError* e=nil;
                    MLMultiArray* a=[[MLMultiArray alloc] initWithShape:@[@1,@(channels),@(V),@(U)]
                        dataType:MLMultiArrayDataTypeFloat32 error:&e];
                    if(!a)fail(e,"output allocation failed");
                    return a;
                };
                ctx->options=[[MLPredictionOptions alloc] init];
                ctx->options.outputBackings=@{@"features":tensor(64),@"logits":tensor(65),@"reliability":tensor(1)};
            }
#endif
            return ctx.release();
        }catch(const std::exception& e){errorText=e.what();return nullptr;}
    }
}
int XFeatCoreMLExtract(void* model,const uint8_t* gray,int width,int height,int stride,
                       int cap,float* xy,float* desc,double* timings){
    @autoreleasepool {
        errorText.clear();
        try {
            if(!model||!gray||width<=0||height<=0||stride<width||cap<1||!xy||!desc||
               int64_t(width)*3!=int64_t(height)*4)throw std::runtime_error("expected 4:3 Gray8 and non-null output");
            auto& ctx=*static_cast<Context*>(model);
            auto t0=Clock::now();
            auto dst=static_cast<float*>(ctx.input.dataPointer);
            if(width==W*3 && height==H*3){
                // Integer area averaging. A 3x3 block has an odd divisor, hence no rounding ties.
                for(int y=0;y<H;++y){
                    auto a=gray+size_t(y)*3*stride;
                    auto b=a+stride,c=b+stride;
                    for(int x=0;x<W;++x){
                        int i=x*3;
                        unsigned sum=a[i]+a[i+1]+a[i+2]+b[i]+b[i+1]+b[i+2]+c[i]+c[i+1]+c[i+2];
                        dst[y*W+x]=float((sum+4u)/9u)/255.f;
                    }
                }
            }else{
                cv::Mat src(height,width,CV_8UC1,const_cast<uint8_t*>(gray),stride);
                cv::Mat resized;
                if(width==W)resized=src;
                else cv::resize(src,resized,cv::Size(W,H),0,0,cv::INTER_AREA);
                for(int j=0;j<H;++j){
                    auto row=resized.ptr<uint8_t>(j);
                    for(int i=0;i<W;++i)dst[j*W+i]=row[i]/255.f;
                }
            }
            auto t1=Clock::now();
            NSError* err=nil;
#ifdef XFEAT_OUTPUT_BACKING
            id<MLFeatureProvider> result=ctx.options?[ctx.model predictionFromFeatures:ctx.provider options:ctx.options error:&err]:
                [ctx.model predictionFromFeatures:ctx.provider error:&err];
#else
            id<MLFeatureProvider> result=[ctx.model predictionFromFeatures:ctx.provider error:&err];
#endif
            if(!result)fail(err,"prediction failed");
            Grid f([result featureValueForName:@"features"].multiArrayValue,64);
            Grid l([result featureValueForName:@"logits"].multiArrayValue,65);
            Grid r([result featureValueForName:@"reliability"].multiArrayValue,1);
            auto t2=Clock::now();
            // Synchronous prediction is finished. Its input now serves as a transposed
            // descriptor buffer of exactly the same length, then gets rewritten next frame.
            static_assert(W*H==64*T);
            int n=decode(ctx,f,l,r,width,height,cap,xy,desc,dst);
            if(timings){timings[0]=ms(t0,t1);timings[1]=ms(t1,t2);timings[2]=ms(t2,Clock::now());}
            return n;
        }catch(const std::exception& e){errorText=e.what();return -1;}
    }
}
