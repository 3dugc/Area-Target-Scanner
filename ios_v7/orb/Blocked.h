// Include inside namespace fast_knn::detail after the original both().
// Only 32-byte binary ORB descriptors. Strides and ties are intentional.
struct Bytes32 {
    uint8x16_t low, high;
    explicit Bytes32(const unsigned char* p):low(vld1q_u8(p)),high(vld1q_u8(p+16)){}
    Bytes32()=default;
    inline uint8x16_t bits(const Bytes32& x) const {
        return vaddq_u8(vcntq_u8(veorq_u8(low,x.low)),vcntq_u8(veorq_u8(high,x.high)));
    }
};
inline uint32x4_t distance4(const Bytes32& q0,const Bytes32& q1,const Bytes32& q2,const Bytes32& q3,const Bytes32& ref){
    const auto a=vpaddq_u8(q0.bits(ref),q1.bits(ref));
    const auto b=vpaddq_u8(q2.bits(ref),q3.bits(ref));
    return vpaddlq_u16(vpaddlq_u8(vpaddq_u8(a,b)));
}
template<int B>
inline void block(const cv::Mat& q,const cv::Mat& t,int j,Top2* table,Matches& rev,int rows) {
    Bytes32 train[B];
    Top2 back[B];
    uint32x4_t columns[B];
    #pragma clang loop unroll(full)
    for(int r=0;r<B;++r) {
        train[r]=Bytes32(t.ptr(j+r));columns[r]=vdupq_n_u32(j+r);
    }
    uint32x4_t ids={0,1,2,3};
    int i=0;
    const auto s=q.step[0];
    for(;i<rows-(rows%4);i+=4){
        const auto* p=q.ptr(i);
        Bytes32 x0(p),x1(p+s),x2(p+2*s),x3(p+3*s);
        Top2 next=table[i/4];
        #pragma clang loop unroll(full)
        for(int r=0;r<B;++r){
            auto d=distance4(x0,x1,x2,x3,train[r]);
            next.add(vsliq_n_u32(columns[r],d,16));
            back[r].add(vsliq_n_u32(ids,d,16));
        }
        table[i/4]=next;
        ids=vaddq_u32(ids,vdupq_n_u32(4));
    }
    if(i<rows){
        const auto* p=q.ptr(i);
        const auto mask=vcgeq_u32(ids,vdupq_n_u32(rows));
        for(int r=0;r<B;++r){
            auto d=distance4(Bytes32(p),Bytes32(p+s),Bytes32(p+2*s),Bytes32(p+3*s),train[r]);
            table[i/4].add(vsliq_n_u32(columns[r],d,16));
            back[r].add(vorrq_u32(mask,vsliq_n_u32(ids,d,16)));
        }
    }
    for(int r=0;r<B;++r) {
        uint32_t first=missing,second=missing;
        for(auto v:{back[r].first,back[r].second}){
            uint32_t keys[4];vst1q_u32(keys,v);
            for(auto key:keys) {
                second=std::min(second,std::max(first,key));first=std::min(first,key);
            }
        }
        emit(rev[j+r],j+r,first,second);
    }
}
template<int B>
inline void blocked(const cv::Mat& query,const cv::Mat& train,Matches& fwd,Matches& rev){
    const cv::Mat q=pack(query,(query.rows+3)&~3,32);
    std::vector<Top2> table(q.rows/4);
    fwd.clear();rev.clear();fwd.resize(query.rows);rev.resize(train.rows);
    int j=0;
    for(;j<=train.rows-B;j+=B)block<B>(q,train,j,table.data(),rev,query.rows);
    for(;j<train.rows;++j)block<1>(q,train,j,table.data(),rev,query.rows);
    for(int i=0;i<query.rows;++i){
        const auto& v=table[i/4];
        emit(fwd[i],i,v.first[i%4],v.second[i%4]);
    }
}
template<class Vocab>
inline bool words(const cv::Mat& x,const Vocab& bank,std::vector<float>& bow) {
    const int n=int(bank.size());
    if(n<1 || n>65535 || bow.size()!=bank.size() || x.cols!=32 || x.rows>65535 || x.empty() || x.type()!=CV_8UC1)return false;
    std::vector<Bytes32> v(n);
    for(int j=0;j<n;++j){
        if(bank[j].descriptor.size()!=32)return false;
        v[j]=Bytes32(bank[j].descriptor.data());
    }
    const cv::Mat q=pack(x,(x.rows+3)&~3,32);
    for(int i=0;i<x.rows;i+=4) {
        const Bytes32 q0(q.ptr(i)),q1(q.ptr(i+1)),q2(q.ptr(i+2)),q3(q.ptr(i+3));
        uint32x4_t best=vdupq_n_u32(missing);
        for(int j=0;j<n;++j){
            const auto d=distance4(q0,q1,q2,q3,v[j]);
            best=vminq_u32(best,vsliq_n_u32(vdupq_n_u32(j),d,16));
        }
        for(int k=0;k<std::min(4,x.rows-i);++k) {
            const auto id=best[k]&65535u;
            bow[id]+=bank[id].idf_weight;
        }
    }
    return true;
}
