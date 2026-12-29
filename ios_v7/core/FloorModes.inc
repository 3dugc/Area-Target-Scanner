// Use only the normal, orientation and height of the visual plane fit. Its
// horizontal location can be off by one or more full floor patterns.
struct RayPair {
    cv::Point2f xy;
    cv::Point3f xyz;
    int query,ref;
    float ratio;
};
using Grid=std::pair<int,int>;
// With rotation held fixed, a ray gives two linear constraints on the camera
// translation. Weight by inverse depth to approximate image-plane distances.
bool initialShift(const Object& obj,const Image& img,const KMat& k,const Mat& R,Vec& t){
    Mat lhs=Mat::zeros();
    Vec rhs(0.,0.,0.);
    for(size_t i=0;i<obj.size();++i){
        auto& a=obj[i];
        const Vec p=R*Vec(a.x,a.y,a.z);
        const double depth=std::max(.1,p[2]+t[2]);
        for(int j=0;j<2;++j){
            const double slope=((j?img[i].y:img[i].x)-k(j,2))/k(j,j);
            const double w=k(j,j)/depth;
            const double e=(slope*p[2]-p[j])*w*w;
            lhs(j,j)+=w*w;
            lhs(2,j)-=w*w*slope;
            lhs(j,2)-=w*w*slope;
            lhs(2,2)+=w*w*slope*slope;
            rhs[j]+=e;rhs[2]-=e*slope;
        }
    }
    return cv::solve(lhs,rhs,t,cv::DECOMP_CHOLESKY) &&
           std::isfinite(t[0]) && std::isfinite(t[1]) && std::isfinite(t[2]);
}
void floorModes(Pool& results,const Buffer& raw,const Candidate& prior,const float* xy,
                const float* xyz,const int* ids,const KMat& k,int w,int h){
    if(prior.n<20 || prior.off>=4 || prior.quality<4 || !(prior.angle<=.75))return;
    auto p=prior.pose;
    Mat base(p[0],p[1],p[2],p[4],p[5],p[6],p[8],p[9],p[10]);
    Vec pos=-(base.t()*Vec(p[3],p[7],p[11]));
    if(!(pos[1]>results.level))return;
    const Mat rays=base.t()*k.inv();
    std::vector<RayPair> pairs;
    std::vector<cv::Point2d> centers;
    std::vector<Grid> votes;
    constexpr double scale=10.;
    for(int i=0;i<raw.count;++i) {
        float s=raw.score[i];
        if(!(s>.6f))continue;
        float ratio=std::sqrt(std::max(0.f,1.f-s)/std::max(1.e-7f,1.f-std::max(raw.nextQ[i],raw.nextM[i])));
        if(!(ratio<.975f))continue;
        const float *u=xy+raw.q[i]*2,*x=xyz+raw.m[i]*3;
        pairs.push_back({{u[0],u[1]},{x[0],x[1],x[2]},raw.q[i],ids[raw.m[i]],ratio});
        if(x[1]>=results.level)continue;
        const Vec v=rays*Vec(u[0],u[1],1.);
        if(!(std::abs(v[1])>.12))continue;
        const double depth=(x[1]-pos[1])/v[1];
        if(!(depth>.1 && depth<8.))continue;
        const double a=x[0]-depth*v[0],b=x[2]-depth*v[2];
        if(!(std::abs(a)<1.e5 && std::abs(b)<1.e5))continue;
        centers.emplace_back(a,b);
        int ix=int(std::floor(a*scale)),iz=int(std::floor(b*scale));
        for(int dx=0;dx<2;++dx)for(int dz=0;dz<2;++dz)votes.emplace_back(ix+dx,iz+dz);
    }
    if(centers.size()<12)return;
    std::sort(votes.begin(),votes.end());
    std::vector<std::pair<int,Grid>> modes;
    for(size_t i=0,j;i<votes.size();i=j) {
        j=i+1;
        while(j<votes.size() && votes[j]==votes[i])++j;
        if(j-i>=12)modes.emplace_back(-int(j-i),votes[i]);
    }
    std::sort(modes.begin(),modes.end());
    std::vector<Grid> used;
    std::vector<double> ux,uz;
    std::vector<int> sel;
    std::vector<std::pair<double,int>> within;
    Image img;Object obj;
    for(auto& mode:modes) {
        auto grid=mode.second;
        bool close=false;
        for(auto& v:used) {
            double dx=v.first-grid.first,dz=v.second-grid.second;
            if(dx*dx+dz*dz<4.41){close=true;break;}
        }
        if(close)continue;
        if(used.size()>=8)break;
        used.push_back(grid);
        ux.clear();uz.clear();
        for(auto c:centers) {
            if(std::abs(c.x*scale-grid.first)>=1. || std::abs(c.y*scale-grid.second)>=1.)continue;
            ux.push_back(c.x);uz.push_back(c.y);
        }
        if(ux.size()<12)continue;
        auto mid=[](std::vector<double>& v){
            std::sort(v.begin(),v.end());return .5*(v[(v.size()-1)/2]+v[v.size()/2]);
        };
        Mat R=base;
        Vec r,t=-(base*Vec(mid(ux),pos[1],mid(uz)));cv::Rodrigues(R,r);
        ++results.modes;
        int step=0;double square=0;
        for(int rad:{60,36,24,18,14,12,12}) {
            within.clear();
            const Mat P=k*R;const Vec shift=k*t;
            for(size_t j=0;j<pairs.size();++j) {
                const auto& a=pairs[j];
                Vec b=P*Vec(a.xyz.x,a.xyz.y,a.xyz.z)+shift;
                if(!(b[2]>.05))continue;
                double dx=b[0]/b[2]-a.xy.x,dy=b[1]/b[2]-a.xy.y;
                if(dx*dx+dy*dy<rad*rad)within.emplace_back(dx*dx+dy*dy,int(j));
            }
            if(within.size()<16)break;
            std::sort(within.begin(),within.end());
            std::array<bool,1200> seen{};
            square=0;sel.clear();obj.clear();img.clear();
            for(auto [e,j]:within) {
                auto& a=pairs[j];
                if(seen.at(a.query))continue;
                seen[a.query]=true;sel.push_back(j);square+=e;
                obj.push_back(a.xyz);img.push_back(a.xy);
                if(sel.size()>=256)break;
            }
            if(sel.size()<16)break;
            if(++step==7)break;
            if(step<=2){
                if(!initialShift(obj,img,k,R,t))break;
                continue;
            }
            if(!cv::solvePnP(obj,img,k,cv::noArray(),r,t,true,cv::SOLVEPNP_ITERATIVE))break;
            cv::Rodrigues(r,R);
        }
        if(step!=7 || sel.size()<20)continue;
        FloorHint proposal;
        auto& c=proposal.c;
        c.n=int(sel.size());c.seed=int(ux.size());c.pairs=int(pairs.size());
        c.rms=std::sqrt(square/c.n);c.angle=sensitivity(obj,R,t,k);
        std::set<int> aboveViews,cells;
        std::map<int,int> supporting;
        for(int j:sel){
            const auto& q=pairs[j];
            if(q.xyz.y>results.level){++c.off;aboveViews.insert(q.ref);}
            c.quality+=q.ratio<.92f;c.strong+=q.ratio<.85f;
            cells.insert(int(q.xy.x*4/w)+4*int(q.xy.y*4/h));
            ++supporting[q.ref];
        }
        if(c.quality<4 || c.off<4 || c.strong<1 || aboveViews.size()<3 || cells.size()<5 ||
           !(c.rms<=8. && c.angle<=.75) || std::count_if(supporting.begin(),supporting.end(),
              [](auto& s){return s.second>=4;})<2)continue;
        Image hull;cv::convexHull(img,hull);proposal.area=cv::contourArea(hull)/(double(w)*h);
        if(proposal.area<.08)continue;
        proposal.highRefs=int(aboveViews.size());proposal.rank=int(used.size());
        for(int i=0;i<3;++i){
            for(int j=0;j<3;++j)c.pose[4*i+j]=R(i,j);
            c.pose[i*4+3]=t[i];
        }
        c.pose[15]=1.;
        auto rank=[](const Candidate& x){return (x.n+2*x.quality+2*x.strong)*std::min(x.off,6);};
        bool repeated=false;
        for(int idx=0;idx<results.floors;++idx){
            auto& before=results.floor[idx];
            if(!local::close(before.c.pose,c.pose))continue;
            if(rank(c)>rank(before.c))before=proposal;
            repeated=true;break;
        }
        if(!repeated && results.floors<int(results.floor.size()))results.floor[results.floors++]=proposal;
    }
    std::stable_sort(results.floor.begin(),results.floor.begin()+results.floors,[](const auto& a,const auto& b){
        auto score=[](const Candidate& c){return (c.n+2*c.quality+2*c.strong)*std::min(c.off,6);};
        return score(a.c)>score(b.c);
    });
}
