// Single-frame route. There is deliberately no AR pose input to this function.
#include "Internal.h"
#include "RecoveryPolicy.h"
#include "XFeatTile.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include "Quarter.h"
#include "Robust.h"
#include "Planar.h"
#include "Balance.h"
#include "UseExtra.h"
#include "Projected.h"
#include "OrbAccess.h"
#include "CheckNative.h"
static int Shifted(void *model,const uint8_t *pixels,int w,int h,float *xy,float *desc,double *parts) {
    // Exactly copyMakeBorder(...,8,0,8,0,BORDER_REFLECT_101)[:height,:width].
    std::vector<uint8_t> shifted(size_t(w)*h);
    for (int y=0;y<h;++y) {
        const uint8_t *input=pixels+size_t(std::abs(y-8))*w;
        uint8_t *row=shifted.data()+size_t(y)*w;
        for (int x=0;x<8;++x) row[x]=input[8-x];
        memcpy(row+8,input,w-8);
    }
    int n=XFeatCoreMLExtract(model,shifted.data(),w,h,w,1200,xy,desc,parts);
    if (n<0) throw std::runtime_error("shifted extraction failed");
    Need(n<=1200,"shifted feature count");
    int keep=0;
    for (int i=0;i<n;++i) {
        float x=xy[i*2]-8.0f,y=xy[i*2+1]-8.0f;
        if (x<0||y<0) continue;
        xy[keep*2]=x;xy[keep*2+1]=y;
        if (keep!=i) memcpy(desc+64*keep,desc+64*i,64*sizeof(float));
        ++keep;
    }
    return keep;
}

namespace {
enum class Route { guided, lost, mix, orbLocal, phase8, planarORB, projected, quarterTurn, tile, v7, views24, xfeat };
struct Observation {
    atx::measurement::Pose camera;
    atx::measurement::Info unit;
    atx::bundle::Packet packet;
    bool hit=false, haveCov=false;
    float confidence=0;
    int support=0;
};

static Observation observe(ATV7Context& ctx, const uint8_t* pixels, int w, int ht, const float* k) {
    auto h=ctx.visual.get();
    auto model=ctx.model.get();
    auto route=ctx.route.get();
    auto guided=ctx.guided.get();
    auto& corrections=ctx.corrections;
    float *xy=ctx.xy.data(), *desc=ctx.descriptors.data();
    const int stride=w;
    const float fx=k[0],fy=k[1],cx=k[2],cy=k[3];
    double parts[3]={}, phaseParts[3]={};
    int count=XFeatCoreMLExtract(model,pixels,w,ht,stride,1200,xy,desc,parts);
    if (count<0) throw std::runtime_error("feature extraction failed");
    Need(count<=1200,"feature count");
    atx::mix::Cache cacheA,cacheB;cacheA.force=true;
    constexpr bool guarded=true;
    atx::expand::Pool extras;
    auto x=route->estimate(xy,desc,count,w,ht,fx,fy,cx,cy,guarded,guarded,&cacheA,&extras);
    Need(!x.deferred || (guarded&&x.accepted),"deferred policy");
    Need(x.proposals>=0 && x.proposals<=3 && (!x.proposals || guarded),"proposal policy");
    const bool orb=!x.accepted||x.deferred;
    atx::independent::Agreement support{cacheA,w,ht,fx,fy,cx,cy};
    atx::independent::Quarter turn{support,*route,model,pixels};
    VLResult r{};VLDebugInfo debug{};
    struct OrbSpace { float xy[2*4096]; uint8_t desc[32*4096]; };
    std::unique_ptr<OrbSpace> buffers;
    atx::mix::Orb current{};
    const atx::mix::Orb* reuse=nullptr;
    if (orb) {
        buffers.reset(new OrbSpace);
        VLOrbFrame save{buffers->xy,buffers->desc,4096,0};
        vl_process_frame_orb_checked(h,pixels,w,ht,fx,fy,cx,cy,&save,atx::independent::Quarter::verify,&turn,&r);
        Need(!turn.failed,"quarter-turn verification");
        Need(save.count>=0 && save.count<=4096,"ORB count out of bounds");
        if(save.count>=20) {
            current={save.count,save.xy,save.descriptors};
            reuse=&current;
        }
        vl_get_debug_info(h,&debug);
        Need((r.state==1 || r.state==2) && std::isfinite(r.confidence) && r.confidence>=0 &&
             r.confidence<=1 && r.matched_features>=0 && (r.state!=1||Rigid(r.pose)) &&
             !debug.akaze_triggered,"invalid ORB result");
    }
    const bool orbHit=orb && r.state==1;
    const bool turned=!orbHit && !x.accepted && turn.pick>=0;
    const atx::Response *choice=!orbHit && x.accepted?&x:(turned?&turn.trial[turn.pick].full:nullptr);
    Route source=orbHit?Route::v7:(choice?(x.deferred?Route::views24:Route::xfeat):Route::lost);
    if(turned)source=Route::quarterTurn;
    const bool canGuide=guarded && atx::recovery::canGuide(x);
    double guidedOut[24]={};
    const bool callGuided=!orbHit && !choice && canGuide;
    bool verified=false;
    int status=0;
    if (callGuided) {
        Need(guided!=nullptr,"missing guided map");
        status=go_cached(guided,pixels,w,ht,fx,fy,cx,cy,x.proposals,x.guesses,guidedOut,reuse);
        Need(status==0 || status==1,"guided query failed");
        if (status==1) {
            Need(Rigid(guidedOut) && guidedOut[16]>0,"guided pose");
            verified=atx::recovery::corroborated(x,guidedOut);
            if (verified) source=Route::guided;
        }
    }
    using Retry=atx::recovery::Retry;
    // Project before either retry overwrites the original xy/desc buffers.
    const bool unresolved=guarded && !orbHit && !choice && !verified;
    const bool evaluateProjection=unresolved;
    atx::local::Result projection;
    if (evaluateProjection) {
        projection=atx::local::recover(*route,x,xy,desc,count,w,ht,fx,fy,cx,cy);
        if (projection.best.accepted) {
            const auto& p=projection.best;
            Need(p.n>0 && std::isfinite(p.angle) && p.angle<=.5 && Rigid(p.pose),"invalid projected pose");
        }
    }
    // N2 retains all of M's priorities. Keep only the small pose record above.
    const bool evaluateRetry=unresolved;
    const Retry original=evaluateRetry?atx::recovery::retry(x):Retry::None;
    const auto skip=atx::balance::choose(x,projection,original);
    const Retry retry=skip==atx::balance::Shortcut::None?original:Retry::None;
    const bool shift=retry==Retry::Shift, tiled=retry==Retry::Tile;
    // The phase and tile passes overwrite xy/desc. Save only the two
    // small pose records needed if the projected candidate ultimately wins.
    const bool early=projection.best.accepted && (shift||tiled) && !turn.attempts;
    atx::robust::Fits earlyFits;
    if(early)earlyFits=atx::robust::optimize(*route,cacheA,projection.best.pose,true,
                                           xy,desc,count,w,ht,fx,fy,cx,cy,&corrections);
    const bool tryPlanar=unresolved && !projection.best.accepted && !turn.attempts &&
                         reuse && atx::evidence::possible(x);
    atx::robust::Fits planarFits;
    if(tryPlanar)
        planarFits=atx::robust::optimize(*route,cacheA,x.first.pose,true,xy,desc,count,w,ht,fx,fy,cx,cy);
    atx::Response phase,tile;
    int np=0,nt=0;
    if (shift) {
        np=Shifted(model,pixels,w,ht,xy,desc,phaseParts);
        phase=route->estimate(xy,desc,np,w,ht,fx,fy,cx,cy,false,false,&cacheB);
        if (phase.accepted) {choice=&phase;source=Route::phase8;}
    }
    else if (tiled) {
        nt=XFeatTileExtract(model,pixels,w,ht,stride,xy,desc);
        if (nt<0) throw std::runtime_error("feature extraction failed");
        Need(nt<=1200,"tile feature count");
        tile=route->estimate(xy,desc,nt,w,ht,fx,fy,cx,cy,false,false,&cacheB);
        if (tile.accepted) {choice=&tile;source=Route::tile;}
    }
    const bool projected=projection.best.accepted && !choice;
    if (projected) source=Route::projected;
    const auto selected=(source==Route::xfeat)?atx::check::Source::XFeat:
        ((orbHit || (source==Route::lost))?atx::check::Source::V7:atx::check::Source::Other);
    auto q=atx::check::apply(x,selected,r,debug,h,guided,pixels,w,ht,fx,fy,cx,cy,reuse);
    if(q.added)source=Route::orbLocal;
    atx::mix::Result fusion;
    if((source==Route::lost) && (shift||tiled)) {
        fusion=atx::mix::recover(x,shift?phase:tile,cacheA,cacheB,atx::mix::view(guided),
                                 pixels,w,ht,fx,fy,cx,cy,reuse);
        if(fusion.best.accepted)source=Route::mix;
    }
    atx::expand::Answer extraResult;
    if((source==Route::lost))
        extraResult=atx::expand::resolve(extras,x,guided,pixels,w,ht,fx,fy,cx,cy,reuse);
    if(!extraResult.route && fusion.stable && (source==Route::lost)){
        extraResult.route=4;extraResult.n=fusion.best.n;extraResult.angle=fusion.best.angle;
        extraResult.strict=fusion.strict;
        std::copy_n(fusion.best.pose,16,extraResult.pose);
    }
    if(!extraResult.route && (source==Route::lost) && !extras.search.rays.empty()){
        auto& work=extras.search;
        atx::expand::probe(work,extras.level,w,ht,fx,fy,cx,cy);
        for(int i=0;i<std::min(3,work.size);++i) {
            auto& opt=work.options[i];
            double v[24]{};FloorSupport support{extras.level};
            ++extraResult.tried;++work.tested;
            int status=go_cached(guided,pixels,w,ht,fx,fy,cx,cy,1,opt.c.pose,v,reuse,&support);
            Need(status>=0,"supplemental verification failure");
            if(!status)continue;
            if(v[16]>work.max){work.max=int(v[16]);work.orbHigh=support.high;work.orbStrong=support.strong;work.orbViews=support.views;}
            const bool mixed=opt.c.n>=24 && opt.c.off>=8 && opt.c.n-opt.c.off>=6 &&
                  opt.c.strong>=1 && opt.c.quality>=3 && opt.c.angle<=.4 && opt.cells>=6 && opt.views>=3 &&
                  support.views>=3 && support.strong>=4 && v[21]<=.10 && v[22]<=2 &&
                  atx::expand::crossCheck(opt,work,extras.level,v,fx,fy,cx,cy);
            if(!(support.high>=6 && support.views>=2 && support.strong>=2 &&
                 v[16]>=(mixed?24:32) && v[20]>=(mixed?8:10) && v[17]<=.35 && v[21]<=.18 && v[22]<=4))continue;
            if(extraResult.route && !atx::local::close(extraResult.pose,v))work.conflict=true;
            if(v[16]<=extraResult.n)continue;
            extraResult.route=6;extraResult.index=i;extraResult.n=int(v[16]);extraResult.strict=int(v[20]);extraResult.angle=v[17];
            std::copy_n(v,16,extraResult.pose);
        }
        if(work.conflict){extraResult.route=0;extraResult.index=-1;}
    }
    double legacyOptical[16];
    for(int j=0;j<16;j++)legacyOptical[j]=(j>=4 && j<12)?-double(r.pose[j]):r.pose[j];
    const double* initial=extraResult.route?extraResult.pose:
        (fusion.best.accepted?fusion.best.pose:
        (q.refined?q.pose:(choice?choice->pose:(projected?projection.best.pose:(verified?guidedOut:(orbHit?legacyOptical:nullptr))))));
    // A quarter-turn verification can be trusted without using misoriented
    // descriptors in a second fit.
    atx::robust::Fits fits;
    if(initial && !turn.attempts){
        if(early && projected){
            Need(initial==projection.best.pose,"projection precedence");
            fits=earlyFits;
        }else{
            const bool local=projected || choice==&x;
            Need(!local || (!shift&&!tiled),"overwritten descriptors");
            fits=atx::robust::optimize(*route,cacheA,initial,local,xy,desc,count,w,ht,fx,fy,cx,cy,&corrections);
        }
    }
    atx::evidence::Check planar;
    if(!initial && tryPlanar){
        planar=atx::evidence::verify(x,planarFits,atx::mix::view(guided),*reuse,w,ht,fx,fy,cx,cy);
        if(planar.accepted){
            fits=planarFits;
            initial=x.first.pose;
            source=Route::planarORB;
        }
    }
    const auto& precision=fits.primary;
    Observation out;
    out.packet=fits.packet;
    if(!initial) return out;
    Need(Rigid(initial),"invalid visual pose");
    if(choice)
        Need((choice->selected==800||choice->selected==1200) && choice->inliers>0 &&
             std::isfinite(choice->angle) && choice->angle<=.5 && Rigid(choice->pose),"invalid XFeat result");
    if(fusion.best.accepted)
        Need(fusion.orb>=20 && fusion.strict>=4 && fusion.best.angle<=.5,"invalid mixed pose");
    if(extraResult.route)
        Need(extraResult.n>=20 && extraResult.angle<=.5,"invalid supplemental pose");

    const int n=extraResult.route ? extraResult.n :
                fusion.best.accepted ? fusion.best.n :
                q.added ? q.inliers :
                choice ? choice->inliers :
                projected ? projection.best.n :
                verified ? int(guidedOut[16]) :
                planar.accepted ? planarFits.feedback.after : r.matched_features;
    const double confidence=planar.accepted ? std::min(.8,planar.distinct/16.) :
        (extraResult.route || fusion.best.accepted) ? std::min(1.,n/50.) :
        q.added ? q.confidence : orbHit ? r.confidence : std::min(1.,n/50.);
    Need(n>0 && confidence>=0 && confidence<=1,"invalid support");
    out.confidence=float(confidence);
    out.support=n;
    const auto& adj=fits.feedback;
    const double* refined=fits.check==5 ? fits.updated :
                           adj.reason==5 ? adj.pose : precision.reason==5 ? precision.pose : initial;
    Need(Rigid(refined),"invalid refinement");

    // The projected-only seed is not a hit when both fits lack support
    // and either component of its uncertainty exceeds the retained bound.
    if(fits.haveCov && source==Route::projected && !extraResult.route &&
       precision.reason==4 && adj.reason==4) {
        double shift2=0.,turn2=0.;
        for(int i=0;i<3;i++) {
            turn2+=144.*fits.unit[7*i];
            shift2+=144.*fits.unit[7*(i+3)];
        }
        constexpr double maxAngle=3.*CV_PI/180.;
        if(shift2>.10*.10 || turn2>maxAngle*maxAngle) return out;
    }
    out.haveCov=fits.haveCov;
    if(out.haveCov) std::copy_n(std::begin(fits.unit),36,out.unit.val);
    for(int i=0;i<3;++i) {
        out.camera.t[i]=refined[4*i+3];
        for(int j=0;j<3;++j) out.camera.R(i,j)=refined[4*i+j];
    }
    out.hit=true;
    return out;
}

using atx::measurement::Pose;
using atx::measurement::Filter;

// Optical and AR camera axes differ by diag(1,-1,-1). The world pose
// changes columns; a camera-from-scan result changes rows.
Pose worldFromOptical(const float* ar) {
    Pose pose;
    for(int i=0;i<3;++i) {
        for(int j=0;j<3;++j) pose.R(i,j)=(j==0 ? 1. : -1.)*ar[4*i+j];
        pose.t[i]=ar[4*i+3];
    }
    return pose;
}
void exportToAR(const Pose& pose, float* result) {
    for(int i=0;i<3;++i) {
        double sign=(i==0 ? 1. : -1.);
        for(int j=0;j<3;++j) result[4*i+j]=float(sign*pose.R(i,j));
        result[4*i+3]=float(sign*pose.t[i]);
    }
    result[15]=1;
    Need(Rigid(result),"invalid filtered pose");
}
} // namespace

int atv7_process(ATV7Context* ctx,const uint8_t* pixels,size_t size,int width,int height,
                 const float* k,const float* ar,uint64_t capture,uint64_t delay,uint64_t epoch,
                 ATV7Result* output) {
    using namespace std::chrono;
    if(!output) return -1;
    *output={};
    if(!ctx || !ctx->route || !pixels || !k || !ar || !Rigid(ar) ||
       width<320 || width>4096 || height<240 || height>3072 || width*3!=height*4 ||
       size!=size_t(width)*height || !(k[0]>0 && k[1]>0) ||
       !std::all_of(k,k+4,[](float x){return std::isfinite(x) && std::abs(x)<1e6;}) ||
       !capture || capture>UINT64_MAX-Filter::age) return -1;
    try {
        const auto start=steady_clock::now();
        const auto current=observe(*ctx,pixels,width,height,k);
        const auto world=worldFromOptical(ar);
        const uint64_t cost=std::max<int64_t>(1,duration_cast<nanoseconds>(steady_clock::now()-start).count());
        const bool stale=cost>=Filter::age || delay>=Filter::age-cost;
        auto display=current.camera;
        if(stale) {
            ctx->window.clear();
        } else {
            const atx::measurement::Input obs{capture,capture+delay+cost,epoch,&world,
                current.hit ? &current.camera : nullptr, current.hit && current.haveCov ? &current.unit : nullptr};
            auto step=ctx->window.ingest(obs,{k[0],k[1],k[2],k[3]},current.packet);
            if(step.reason==atx::bundle::Reason::Invalid) ctx->window.clear();
            else display=step.camera;
            output->window=int(step.reason);
        }
        if(!current.hit) return 0;
        exportToAR(current.camera,output->raw);
        exportToAR(display,output->display);
        output->confidence=current.confidence;
        output->inliers=current.support;
        return 1;
    } catch(...) {
        ctx->window.clear();
        *output={};
        return -2;
    }
}
