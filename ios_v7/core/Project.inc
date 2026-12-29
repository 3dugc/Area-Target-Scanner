// Included in XRoute.cpp. Reuse the same feature coordinates and FP32 descriptors.
// The proposed pose restricts the descriptor search, never initializes the PnP.
namespace {
struct BestLocal {
    float s=.55f, second=.55f;
    int index=-1;
    void update(float score, int j) {
        if(score>s || (score==s && j<index)) {
            second=s;s=score;index=j;
        } else if(score>second)second=score;
    }
};
inline float dot64(const float *a,const float *b) {
    float32x4_t s0=vdupq_n_f32(0),s1=s0,s2=s0,s3=s0;
    for(int i=0;i<64;i+=16){
        s0=vfmaq_f32(s0,vld1q_f32(a+i),vld1q_f32(b+i));
        s1=vfmaq_f32(s1,vld1q_f32(a+i+4),vld1q_f32(b+i+4));
        s2=vfmaq_f32(s2,vld1q_f32(a+i+8),vld1q_f32(b+i+8));
        s3=vfmaq_f32(s3,vld1q_f32(a+i+12),vld1q_f32(b+i+12));
    }
    return vaddvq_f32(vaddq_f32(vaddq_f32(s0,s1),vaddq_f32(s2,s3)));
}
}
Candidate Route::project(const float* xy,const float* desc,int count,int width,int height,
                         double fx,double fy,double cx,double cy,const double* pose,int radius,mix::Cache* gather) const {
    if(gather){gather->points.clear();gather->witness.clear();}
    if(radius<8||radius>256||!pose)throw std::invalid_argument("invalid projection arguments");
    for(int i=0;i<16;++i)if(!std::isfinite(pose[i]))throw std::invalid_argument("nonfinite pose");
    if(count<0||count>1200||width<32||height<32||width>8192||height>8192||
       (count&&(!xy||!desc))||!(fx>0&&fy>0&&std::isfinite(fx+fy)&&std::isfinite(cx)&&std::isfinite(cy)))
        throw std::invalid_argument("invalid query");
    if(count<10)return {};
    const int cols=(width+radius-1)/radius, rows=(height+radius-1)/radius;
    std::vector<int> head(cols*rows,-1), links(count);
    for(int i=0;i<count;++i) {
        if(!(xy[2*i]>=0&&xy[2*i]<width&&xy[2*i+1]>=0&&xy[2*i+1]<height))
            throw std::invalid_argument("invalid projection point");
        const float norm=dot64(desc+i*64,desc+i*64);
        if(!(norm>.99f&&norm<1.01f))throw std::invalid_argument("bad descriptor");
        int cell=(int(xy[i*2+1])/radius)*cols+int(xy[i*2])/radius;
        links[i]=head[cell];head[cell]=i;
    }
    const KMat k(fx,0,cx,0,fy,cy,0,0,1);
    const cv::Matx34d p=k*cv::Matx34d(pose);
    std::vector<BestLocal> query(count),ref;
    Buffer raw(count_);
    for(int b=0,end;b<count_;b=end) {
        end=b+1;
        while(end<count_&&mapIds_[b]==mapIds_[end])++end;
        std::fill(query.begin(),query.end(),BestLocal{});
        ref.assign(end-b,BestLocal{});
        for(int j=b;j<end;++j) {
            const float* w=mapXYZ_+3*j;
            V3 q=p*cv::Vec4d(w[0],w[1],w[2],1.);
            if(!(q[2]>.05))continue;
            double x=q[0]/q[2], y=q[1]/q[2];
            if(!(x>=-radius && x<width+radius && y>=-radius && y<height+radius))continue;
            int col=std::max(0,int(x)/radius),row=std::max(0,int(y)/radius);
            for(int r=std::max(row-1,0);r<=std::min(row+1,rows-1);++r)
            for(int c=std::max(col-1,0);c<=std::min(col+1,cols-1);++c)
            for(int i=head[r*cols+c];i!=-1;i=links[i]) {
                double u=x-xy[2*i],v=y-xy[2*i+1];
                if(u*u+v*v>radius*radius)continue;
                float score=dot64(desc+64*i,mapDesc_+64*j);
                query[i].update(score,j);
                ref[j-b].update(score,i);
            }
        }
        for(int i=0;i<count;++i) {
            const auto& a=query[i];
            if(a.s<.65f || a.index<0 || ref[a.index-b].index!=i)continue;
            int j=raw.count++;
            raw.q[j]=i;raw.m[j]=a.index;
            raw.score[j]=a.s;raw.nextQ[j]=a.second;raw.nextM[j]=ref[a.index-b].second;
        }
    }
    Group group=filter(raw,xy,mapXYZ_,mapIds_,12);
    if(gather){
        auto& pairs=gather->witness;
        pairs.reserve(group.pairs.size());
        for(const auto& a:group.pairs)
            pairs.push_back({a.xy.x,a.xy.y,a.xyz.x,a.xyz.y,a.xyz.z,a.ratio,a.ref,a.index,a.feature});
        return {};
    }
    auto result=evaluate(group,k,width,height,3);
    result.accepted=result.accepted && result.angle<=.5;
    return result;
}
