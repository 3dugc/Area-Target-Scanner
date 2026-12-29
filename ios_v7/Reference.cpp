#include "ReferenceFit.h"
#include <CommonCrypto/CommonDigest.h>
#include <cstdio>

using namespace atx::reference;
struct ATV7Builder {
    ATV7Context *ctx;
    std::unique_ptr<Mesh> mesh;
    int selected, count;
    Features reference;
};

ATV7Builder* atv7_builder_create(ATV7Context* ctx,const void* vertices,size_t n,
        const void* faces,size_t m,int selected,int count) {
    try {
        Need(ctx && !ctx->route && selected>=1 && selected<=128 &&
             count>=selected && count<=8192,"view budget");
        auto builder=std::make_unique<ATV7Builder>();
        builder->ctx=ctx;
        builder->mesh=std::make_unique<Mesh>(vertices,n,faces,m);
        builder->selected=selected;
        builder->count=count;
        auto& f=builder->reference;
        const size_t maxPoints=896*selected;
        f.views.reserve(selected);
        f.ids.reserve(maxPoints);
        f.points.reserve(maxPoints);
        f.pixels.reserve(maxPoints);
        f.desc.reserve(64*maxPoints);
        return builder.release();
    } catch (...) { return nullptr; }
}
void atv7_builder_destroy(ATV7Builder *builder) { delete builder; }

int atv7_add_view(ATV7Builder *b,int id,const uint8_t* gray,size_t size,int w,int h,
                  const double* k,const double* pose) {
    try {
        Need(b && b->mesh && id>=0 && id<b->count && pose && Rigid(pose),"reference pose");
        auto& f=b->reference;
        Need(f.views.size()<size_t(b->selected) && (f.views.empty() || f.views.back().id<id),
             "view order");
        Need(gray && k && w>=320 && w<=4096 && h>=240 && h<=3072 && w*3==h*4 &&
             size==size_t(w)*h && k[0]>0 && k[1]>0,"reference image");
        for (int j=0;j<4;++j) Need(std::isfinite(k[j]) && std::abs(k[j])<1e6,"calibration");
        Rotation world;
        Vec center;
        for (int i=0;i<3;++i) {
            center[i]=pose[4*i+3];
            for (int j=0;j<3;++j) world(i,j)=(j ? -1. : 1.)*pose[4*i+j];
        }
        auto *xy=b->ctx->xy.data(), *desc=b->ctx->descriptors.data();
        int num=XFeatCoreMLExtract(b->ctx->model.get(),gray,w,h,w,1200,xy,desc,nullptr);
        Need(num>=0 && num<=1200,"reference extraction");
        const int first=int(f.ids.size());
        for (int i=0;i<num && f.ids.size()<size_t(first+896);++i) {
            auto x=xy[2*i], y=xy[2*i+1];
            auto direction=world*Vec((x-k[2])/k[0],(y-k[3])/k[1],1.);
            Point hit;
            if (!b->mesh->cast(center,direction,hit)) continue;
            f.ids.push_back(id);
            f.points.push_back(hit);
            f.pixels.emplace_back(x,y);
            f.desc.insert(f.desc.end(),desc+64*i,desc+64*(i+1));
        }
        f.views.push_back({id,center,world.inv(),cv::Vec4d(k),first,int(f.ids.size())});
        return int(f.ids.size())-first;
    } catch (...) { return -1; }
}

namespace {
class Writer {
    std::unique_ptr<FILE,decltype(&std::fclose)> handle_;
    CC_SHA256_CTX hash_;
public:
    explicit Writer(const std::string& path):
        handle_(std::fopen(path.c_str(),"wbx"),std::fclose) {
        Need(handle_ && CC_SHA256_Init(&hash_),"create map");
    }
    void write(const void *p,size_t n) {
        Need(n<=UINT32_MAX && std::fwrite(p,1,n,handle_.get())==n &&
             CC_SHA256_Update(&hash_,p,CC_LONG(n)),"write map");
    }
    std::string close() {
        Need(std::fclose(handle_.release())==0,"close map");
        unsigned char bytes[32];
        CC_SHA256_Final(bytes,&hash_);
        std::string result;
        constexpr char hex[]="0123456789abcdef";
        for (auto v:bytes) { result+=hex[v>>4]; result+=hex[v&15]; }
        return result;
    }
};
}

int atv7_builder_write(ATV7Builder *b,const char* directory,ATV7Cancelled cancelled,void *user) {
    try {
        Need(b && b->mesh && directory && directory[0],"invalid build context");
        const Stop stop{cancelled,user};
        stop.check();
        auto& f=b->reference;
        int n=int(f.ids.size());
        Need(int(f.views.size())==b->selected && n>=32,"insufficient surface observations");
        b->mesh.reset();
        const std::string root=std::string(directory)+"/";
        static_assert(sizeof(Point)==12 && sizeof(int)==4);
        Writer map(root+"xfeat.bin");
        int dim=64;
        map.write("ATX64V1",8);
        map.write(&n,4);
        map.write(&dim,4);
        map.write(f.ids.data(),4*n);
        map.write(f.points.data(),12*n);
        map.write(f.desc.data(),256*n);
        const auto digest=map.close();
        stop.check();
        auto pairs=link(f,stop);
        std::vector<float>().swap(f.desc);
        auto corrections=fit(f,pairs,b->count,stop);
        Writer calibration(root+"corrections.bin");
        calibration.write("ATXREF01",8);
        calibration.write(&b->count,4);
        calibration.write(digest.data(),64);
        calibration.write(corrections.data(),120*b->count);
        calibration.close();
        return n;
    } catch (...) { return -1; }
}
