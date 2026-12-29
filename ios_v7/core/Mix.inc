// Include in XRoute.cpp within namespace atx, after Project.inc.
namespace mix {
#include "Stability.inc"
bool eligible(const Response& a,const Response& b) {
    if (a.accepted || b.accepted || !a.retry || !b.retry) return false;
    const Candidate* p[]={&a.first,&a.second,&b.first,&b.second};
    for (int i=0;i<4;i++) {
        if (p[i]->seed<10 || p[i]->n<20) return false;
        for (int j=0;j<i;j++) if(!local::close(p[i]->pose,p[j]->pose))return false;
    }
    return true;
}
Result recover(const Response& a,const Response& b,const Cache& main,const Cache& extra,
               const Map& map,const uint8_t* gray,int w,int h,double fx,double fy,double cx,double cy,const Orb* orb) {
    Result z;
    if (!eligible(a,b))return z;
    if(w<=0 || w>8192 || h<=0 || h>8192 || !(fx>0 && fy>0 && std::isfinite(fx+fy+cx+cy)) ||
       map.count<=0 || map.count>400000 || !map.ids || !map.xyz || !map.desc ||
       main.points.size()!=size_t(a.first.pairs) || extra.points.size()!=size_t(b.first.pairs))
        throw std::invalid_argument("invalid revisit input");
    z.attempted=true;
    cv::Mat desc;
    std::vector<float> xy;
    Orb current{};
    if (!orb) {
        if(!gray)throw std::invalid_argument("invalid grayscale input");
        atx_orb::Scope temporaryPyramid;
        cv::Mat enhanced;
        cv::createCLAHE(2.,cv::Size(8,8))->apply(cv::Mat(h,w,CV_8UC1,const_cast<uint8_t*>(gray)),enhanced);
        std::vector<cv::KeyPoint> keys;
        cv::ORB::create(3000)->detectAndCompute(enhanced,cv::noArray(),keys,desc);
        if(keys.size()<20)return z;
        if (desc.rows!=int(keys.size()) || desc.cols!=32 || desc.type()!=CV_8U || !desc.isContinuous())
            throw std::runtime_error("bad ORB shape");
        xy.reserve(2*keys.size());
        for(const auto& kp:keys) {xy.push_back(kp.pt.x);xy.push_back(kp.pt.y);}
        current={desc.rows,xy.data(),desc.data};
        orb=&current;
    }
    if(orb->count<20)return z;
    if(orb->count>65535 || !orb->xy || !orb->desc) throw std::invalid_argument("invalid ORB query");
    const KMat k(fx,0,cx,0,fy,cy,0,0,1);
    const auto* pose=b.first.pose;
    const cv::Matx34d projection=k*cv::Matx34d(pose);
    Group group;
    int n;
    {
        std::vector<int> mi(map.count),qi(map.count);
        std::vector<double> ratio(map.count);
        n=local_pairs(0,w,h,32.,projection.val,map.count,map.ids,map.xyz,map.desc,
                      orb->count,orb->xy,orb->desc,mi.data(),qi.data(),ratio.data());
        if(n<0 || n>map.count)throw std::runtime_error("local_pairs failed");
        if(n<20)return z;
        group.pairs.reserve(n+main.points.size()+extra.points.size());
        for(int j=0;j<n;++j) {
            const float *q=orb->xy+2*qi[j], *m=map.xyz+3*mi[j];
            group.pairs.push_back({{q[0],q[1]},{m[0],m[1],m[2]},map.ids[mi[j]],float(ratio[j]),0.f});
        }
    }
    for (const auto* pool:{&extra,&main})for (auto& f:pool->points)
        group.pairs.push_back({{f.x,f.y},{f.X,f.Y,f.Z},f.ref,f.ratio,0.f});
    KMat rotation(pose[0],pose[1],pose[2],pose[4],pose[5],pose[6],pose[8],pose[9],pose[10]);
    V3 r,t(pose[3],pose[7],pose[11]);
    cv::Rodrigues(rotation,r);
    Support pass;
    for(int radius:{14,11,10,9}) {
        if(!pass.gather(group,k,rotation,t,radius))return z;
        if(radius==9)break;
        if(!cv::solvePnP(pass.object,pass.image,k,cv::noArray(),r,t,true,cv::SOLVEPNP_ITERATIVE))return z;
        cv::Rodrigues(r,rotation);
    }
    auto& c=z.best;
    c.n=int(pass.kept.size());c.pairs=int(group.pairs.size());c.seed=b.first.seed;
    std::map<int,int> votes;
    std::set<int> cells;
    std::vector<float> y;
    for(int j:pass.kept) {
        const auto& f=group.pairs[j];
        if(j<n){++z.orb;z.strict+=f.ratio<.75f;}
        else if(size_t(j-n)<extra.points.size())++z.extra;
        else ++z.main;
        c.quality+=f.ratio<(j<n?.75f:.92f);
        c.strong+=f.ratio<(j<n?.75f:.85f);
        ++votes[f.ref];
        cells.insert(int(f.xy.x*4/w)+4*int(f.xy.y*4/h));
        y.push_back(f.xyz.y);
    }
    z.cells=int(cells.size());
    std::vector<int> v={0,0,0};
    for(auto pair:votes)v.push_back(pair.second);
    std::partial_sort(v.begin(),v.begin()+3,v.end(),std::greater<int>());
    std::copy_n(v.begin(),3,z.votes);
    std::sort(y.begin(),y.end());
    float median=.5f*(y[(c.n-1)/2]+y[c.n/2]);
    for(float u:y)c.off+=std::abs(u-median)>.15f;
    Image hull;cv::convexHull(pass.image,hull);
    z.area=cv::contourArea(hull)/(double(w)*h);
    c.rms=std::sqrt(pass.sum/c.n);c.angle=sensitivity(pass.object,rotation,t,k);
    for(int i=0;i<3;++i){
        for(int j=0;j<3;++j)c.pose[4*i+j]=rotation(i,j);
        c.pose[4*i+3]=t[i];
    }
    c.pose[15]=1;
    c.accepted=z.orb>=20 && z.strict>=4 && z.main>=4 && z.extra>=4 && z.main+z.extra>=20 &&
        c.n>=20 && v[0]>=8 && v[1]>=4 && c.quality>=12 && c.strong>=4 &&
        z.area>=.035 && z.cells>=4 && c.off>=8 && c.rms<=6 && c.angle<=.5;
    for(auto* q:{&a.first,&a.second,&b.first,&b.second})
        if(!local::close(c.pose,q->pose)) c.accepted=false;
    if(!c.accepted) {
        z.stable=spatialCheck(group,pass,n,n+int(extra.points.size()),k,rotation,t,w,h,z);
        for(auto* q:{&a.first,&a.second,&b.first,&b.second})
            if(!local::close(c.pose,q->pose))z.stable=false;
    }
    return z;
}
} // namespace mix
