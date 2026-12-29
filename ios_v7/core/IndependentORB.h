#pragma once
#include "hamming_knn.h"
#include "Mix.h"
#include <algorithm>
#include <stdexcept>
namespace atx::evidence {
template<typename Emit>
void correspond(const mix::Map& map,const mix::Orb& current,Emit emit) {
    if(!map.count||current.count<2)return;
    cv::Mat query(current.count,32,CV_8UC1,const_cast<uint8_t*>(current.desc));
    vl_hamming::Rows a,b;
    for(int start=0;start<map.count;){
        int end=start+1;
        while(end<map.count && map.ids[end]==map.ids[start])++end;
        const int n=end-start;
        if(n>=2){
            cv::Mat ref(n,32,CV_8UC1,const_cast<uint8_t*>(map.desc+32*start));
            if(!vl_hamming::accelerated(query,ref,a,b))throw std::runtime_error("invalid ORB input");
            for(int i=0;i<current.count;++i){
                const auto& u=a[i];
                if(u.first<0 || !u.passes(.96f))continue;
                const auto& v=b[u.first];
                if(v.first!=i || !v.passes(.96f))continue;
                emit(i,start+u.first,u.distance,u.next,v.next);
            }
        }
        start=end;
    }
}
}
