#pragma once
// Only for an isolated, CPU-only OpenCV runtime. Install once, before any
// worker threads start. Never replace a third-party allocator.
#include <opencv2/core.hpp>
#include <atomic>
#include <memory>
#include <cstdint>
#include <sys/mman.h>
namespace atx_orb {
struct Counters {
    std::atomic<uint64_t> calls{0},total{0},live{0},fallback{0},failed{0};
};
inline Counters stats;
inline thread_local bool scoped=false;
struct Scope {
    bool previous;
    Scope():previous(scoped){scoped=true;}
    Scope(const Scope&)=delete;
    Scope& operator=(const Scope&)=delete;
    ~Scope(){scoped=previous;}
};
struct Unmap {
    size_t n;
    void operator()(void* p)const noexcept {
        if(munmap(p,n))++stats.failed;
        else stats.live-=n;
    }
};
// The standard allocator owns UMatData. The mapping, like an external Mat
// buffer, has USER_ALLOCATED set. The last owner releases allocatorContext.
class PrivateImages final:public cv::MatAllocator {
    cv::MatAllocator* std_;
public:
    explicit PrivateImages(cv::MatAllocator* stdAlloc):std_(stdAlloc){}
    cv::UMatData* allocate(int d,const int* size,int type,void* data,size_t* step,
                           cv::AccessFlag access,cv::UMatUsageFlags use) const override {
        auto normal=[&](){return std_->allocate(d,size,type,data,step,access,use);};
        if(!scoped || data || d!=2 || !size || !step || type!=CV_8UC1 ||
           size[0]<=0 || size[1]<=0 || size[0]>16384 || size[1]>16384 ||
           use!=cv::USAGE_DEFAULT)return normal();
        const size_t n=size_t(size[0])*size[1];
        if(n<4*1024*1024)return normal();
        void* p=mmap(nullptr,n,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANON,-1,0);
        if(p==MAP_FAILED){++stats.fallback;return normal();}
        stats.live+=n;
        std::shared_ptr<void> mapping(p,Unmap{n});
        // Mat::create requests plain dense storage. Passing a pointer requires
        // both strides be supplied, even if step[] was uninitialized.
        size_t strides[]={size_t(size[1]),1};
        auto* u=std_->allocate(d,size,type,p,strides,access,use);
        if(!u){++stats.fallback;return normal();}
        if(u->size!=n || u->origdata!=p || u->data!=p ||
           !(u->flags&cv::UMatData::USER_ALLOCATED) || u->allocatorContext) {
            std_->deallocate(u);++stats.fallback;return normal();
        }
        step[0]=strides[0];step[1]=strides[1];
        u->allocatorContext=std::move(mapping);
        ++stats.calls;stats.total+=n;
        return u;
    }
    bool allocate(cv::UMatData* data,cv::AccessFlag a,cv::UMatUsageFlags u)const override {
        return std_->allocate(data,a,u);
    }
    void deallocate(cv::UMatData* data)const override {std_->deallocate(data);}
};
inline bool install(){
    static PrivateImages allocator(cv::Mat::getStdAllocator());
    if(cv::Mat::getDefaultAllocator()==&allocator)return true;
    if(cv::Mat::getDefaultAllocator()!=cv::Mat::getStdAllocator())return false;
    cv::Mat::setDefaultAllocator(&allocator);
    return cv::Mat::getDefaultAllocator()==&allocator;
}
}
