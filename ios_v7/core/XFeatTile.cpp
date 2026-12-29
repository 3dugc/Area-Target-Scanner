#include "XFeatTile.h"
#include "XFeatCoreML.h"
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cstring>
#include <vector>
#include <exception>

int XFeatTileExtract(void* model, const uint8_t* gray, int width, int height,
                     int stride, float* xy, float* descriptors) {
    constexpr int W=896,H=672,TW=640,TH=480,perTile=300,limit=1200;
    if(!model || !gray || !xy || !descriptors || width<=0 || height<=0 ||
       stride<width || int64_t(width)*3!=int64_t(height)*4)return -1;
    try {
        cv::Mat source(height,width,CV_8UC1,const_cast<uint8_t*>(gray),stride),scaled;
        cv::resize(source,scaled,{W,H},0,0,cv::INTER_AREA);
        std::vector<float> scratch(limit*66);
        float *p=scratch.data(), *q=p+2*limit;
        int counts[4]{};
        const float scale=float(width)/W;
        for(int t=0;t<4;++t){
            const int right=t%2,bottom=t/2;
            const int left=right*(W-TW),top=bottom*(H-TH);
            int n=XFeatCoreMLExtract(model,scaled.ptr<uint8_t>(top)+left,TW,TH,
                                     int(scaled.step[0]),limit,p,q,nullptr);
            if(n<0 || n>limit)return -1;
            for(int j=0;j<n && counts[t]<perTile;++j){
                float x=p[2*j]+left, y=p[2*j+1]+top;
                if((x>=W/2)!=bool(right) || (y>=H/2)!=bool(bottom))continue;
                int i=4*counts[t]+t;
                ++counts[t];
                xy[2*i]=(x+.5f)*scale-.5f;
                xy[2*i+1]=(y+.5f)*scale-.5f;
                std::memcpy(descriptors+64*i,q+64*j,64*sizeof(float));
            }
        }
        // Compact in place while preserving the interleaved order of the four tiles.
        int n=0;
        for(int i=0;i<limit;++i){
            if(i/4>=counts[i%4])continue;
            if(n!=i){
                xy[2*n]=xy[2*i];xy[2*n+1]=xy[2*i+1];
                std::memcpy(descriptors+64*n,descriptors+64*i,64*sizeof(float));
            }
            ++n;
        }
        return n;
    } catch(const std::exception&) { return -1; }
}
