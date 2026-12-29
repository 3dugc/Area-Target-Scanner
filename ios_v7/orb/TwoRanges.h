// Called synchronously for a single candidate keyframe. Both ranges write to
// disjoint reverse rows and private forward buffers. No shared RANSAC state.
#if defined(__APPLE__) && defined(__aarch64__)
struct Ranges {
    const cv::Mat& q;
    const cv::Mat& train;
    Matches& rev;
    const int rows;
    std::vector<Top2> forward[2];
    std::exception_ptr errors[2];
    Ranges(const cv::Mat& a,const cv::Mat& b,Matches& r,int n):q(a),train(b),rev(r),rows(n) {
        for(auto& part:forward)part.resize(a.rows/4);
    }
    static void run(void* raw,size_t side) noexcept {
        Ranges& p=*static_cast<Ranges*>(raw);
        const int n=p.train.rows;
        const int split=((n/2)/2)*2;
        int first=side?split:0,last=side?n:split;
        auto* table=p.forward[side].data();
        try {
            for(;first+1<last;first+=2)block<2>(p.q,p.train,first,table,p.rev,p.rows);
            if(first<last)block<1>(p.q,p.train,first,table,p.rev,p.rows);
        }catch(...){p.errors[side]=std::current_exception();}
    }
};
inline void twoRanges(const cv::Mat& query,const cv::Mat& train,Matches& fwd,Matches& rev) {
    if(int64_t(query.rows)*train.rows<500000 || train.rows<4) {
        blocked<2>(query,train,fwd,rev);return;
    }
    cv::Mat q=pack(query,(query.rows+3)&~3,32);
    fwd.clear();rev.clear();fwd.resize(query.rows);rev.resize(train.rows);
    Ranges ranges(q,train,rev,query.rows);
    dispatch_apply_f(2,dispatch_get_global_queue(QOS_CLASS_USER_INITIATED,0),&ranges,Ranges::run);
    for(auto& err:ranges.errors)if(err)std::rethrow_exception(err);
    for(int i=0;i<q.rows/4;++i) {
        auto& v=ranges.forward[0][i];auto& w=ranges.forward[1][i];
        v.add(w.first);v.add(w.second);
        for(int k=0;k<4 && i*4+k<query.rows;++k)
            emit(fwd[4*i+k],4*i+k,v.first[k],v.second[k]);
    }
}
#endif
