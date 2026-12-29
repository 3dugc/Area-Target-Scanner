namespace expand {
void defer(Search& work,const Buffer& raw,const float* xy,const float* xyz,const int* ids){
    work.rays.reserve(raw.count);
    for(int i=0;i<raw.count;++i) {
        float s=raw.score[i];
        if(!(s>.6f))continue;
        float r=std::sqrt(std::max(0.f,1.f-s)/std::max(1.e-7f,1.f-std::max(raw.nextQ[i],raw.nextM[i])));
        if(!(r<.975f))continue;
        const float *u=xy+raw.q[i]*2,*x=xyz+raw.m[i]*3;
        work.rays.push_back({u[0],u[1],x[0],x[1],x[2],r,(1.f-r)*(1.f-r)*std::max(.01f,s-.5f),raw.q[i],ids[raw.m[i]]});
    }
}
namespace {
struct Region {
    int ref;
    double total=0,upper=0;
    std::vector<int> high;
};
struct Seed {
    Mat R;
    Vec t;
    double score;
    int rank=0,key=0;
};
bool finiteVec(const Vec& v) {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}
inline double error2(const Ray& a,const Mat& P,const Vec& shift) {
    Vec z=P*Vec(a.x,a.y,a.z)+shift;
    if(!(z[2]>.05))return 1.e20;
    const double x=z[0]/z[2]-a.u,y=z[1]/z[2]-a.v;
    return x*x+y*y;
}
double priority(const Mode& a){
    const auto& c=a.c;
    return (c.n+2*c.quality)*std::min(1.,a.area/.15)/(1.+c.angle);
}
void polish(Search& work,const Seed& seed,const KMat& k,float level,int w,int h){
    const auto& obs=work.rays;
    Vec r,t=seed.t;Mat R=seed.R;
    cv::Rodrigues(R,r);
    ++work.refits;
    std::vector<std::pair<double,int>> ids;
    std::vector<int> sel;
    Object xyz;Image uv;
    int step=0;
    double sum=0;
    for(int px:{64,42,28,20,15,12,12}){
        Mat P=k*R;Vec shift=k*t;
        ids.clear();
        for(size_t j=0;j<obs.size();++j){
            double e=error2(obs[j],P,shift);
            if(e<px*px)ids.emplace_back(e,int(j));
        }
        if(ids.size()<12)return;
        std::sort(ids.begin(),ids.end());
        std::array<bool,1200> used{};
        xyz.clear();uv.clear();sel.clear();sum=0;
        for(auto [e,j]:ids){
            const auto& a=obs[j];
            if(used.at(a.query))continue;
            used[a.query]=true;sum+=e;
            xyz.emplace_back(a.x,a.y,a.z);uv.emplace_back(a.u,a.v);sel.push_back(j);
            if(sel.size()==256)break;
        }
        if(sel.size()<12)return;
        if(++step==7)break;
        if(!cv::solvePnP(xyz,uv,k,cv::noArray(),r,t,true,cv::SOLVEPNP_ITERATIVE))return;
        if(!finiteVec(r)||!finiteVec(t))return;
        cv::Rodrigues(r,R);
    }
    if(sel.size()<16 || !((-(R.t()*t))[1]>level))return;
    Mode option;
    auto& c=option.c;
    c.n=int(sel.size());c.rms=std::sqrt(sum/c.n);c.pairs=int(obs.size());c.seed=int(seed.score);
    std::map<int,int> support;
    std::set<int> cells;
    for(int i:sel) {
        const auto& a=obs[i];++support[a.ref];
        c.off+=a.y>level;
        c.quality+=a.ratio<.92f;c.strong+=a.ratio<.85f;
        cells.insert(int(a.u*4/w)+4*int(a.v*4/h));
    }
    if(c.off<8 || c.quality<2 || cells.size()<5 || c.rms>8) return;
    option.views=int(std::count_if(support.begin(),support.end(),[](auto& a){return a.second>=4;}));
    if(option.views<2)return;
    Image hull;cv::convexHull(uv,hull);
    option.area=cv::contourArea(hull)/(double(w)*h);
    if(option.area<.10)return;
    c.angle=sensitivity(xyz,R,t,k);
    if(!(c.angle<=.75))return;
    option.kept=sel;option.rank=seed.rank;option.score=seed.score;option.key=seed.key;option.cells=int(cells.size());
    for(int i=0;i<3;++i){
        for(int j=0;j<3;++j)c.pose[4*i+j]=R(i,j);
        c.pose[4*i+3]=t[i];
    }
    c.pose[15]=1.;
    for(int i=0;i<work.size;++i) {
        auto& v=work.options[i];
        if(!local::close(c.pose,v.c.pose))continue;
        if(priority(option)>priority(v))v=option;
        return;
    }
    if(work.size<int(work.options.size()))work.options[work.size++]=option;
    else {
        auto low=std::min_element(work.options.begin(),work.options.end(),[](const auto& a,const auto& b){return priority(a)<priority(b);});
        if(priority(option)>priority(*low))*low=option;
    }
}
}
// Project the exact final XFeat support through the independently fitted ORB
// camera. A mixed fit must still explain both sets of heights.
bool crossCheck(const Mode& candidate,const Search& work,float level,const double* pose,
                double fx,double fy,double cx,double cy){
    const Mat R(pose[0],pose[1],pose[2],pose[4],pose[5],pose[6],pose[8],pose[9],pose[10]);
    const Mat k(fx,0,cx,0,fy,cy,0,0,1);
    Mat P=k*R;Vec t=k*Vec(pose[3],pose[7],pose[11]);
    int high=0,low=0;std::set<int> refs;
    for(int j:candidate.kept) {
        const auto& pt=work.rays.at(j);
        if(!(error2(pt,P,t)<=16.*16.))continue;
        if(pt.y>level)++high;else ++low;
        refs.insert(pt.ref);
    }
    return high>=8 && low>=6 && refs.size()>=3 && 10*(high+low)>=7*candidate.c.n;
}
void probe(Search& work,float level,int w,int h,double fx,double fy,double cx,double cy){
    if(work.rays.empty())return;
    const KMat k(fx,0,cx,0,fy,cy,0,0,1);
    std::vector<Region> regions;
    const auto& obs=work.rays;
    for(int j=0;j<int(obs.size());++j) {
        const auto& a=obs[j];
        if(regions.empty()||regions.back().ref!=a.ref)regions.push_back({a.ref,0,0,{}});
        auto& z=regions.back();z.total+=a.weight;
        if(a.y>level){z.upper+=a.weight;z.high.push_back(j);}
    }
    std::set<int> chosen;
    std::vector<int> order(regions.size());
    std::iota(order.begin(),order.end(),0);
    for(bool upper:{false,true}) {
        const size_t cap=std::min<size_t>(6,order.size());
        auto score=[&](int i){return upper?regions[i].upper:regions[i].total;};
        std::partial_sort(order.begin(),order.begin()+cap,order.end(),[&](int a,int b){
            return score(a)!=score(b)?score(a)>score(b):a<b;
        });
        chosen.insert(order.begin(),order.begin()+cap);
    }
    std::vector<Seed> seeds;
    for(int j:chosen){
        auto& region=regions[j];auto& group=region.high;
        if(group.size()<8)continue;
        ++work.considered;
        std::stable_sort(group.begin(),group.end(),[&](int a,int b){return obs[a].weight>obs[b].weight;});
        if(group.size()>80)group.resize(80);
        const int n=std::min<int>(10,group.size());
        std::vector<Seed> local;
        std::vector<Vec> rv,tv;
        std::array<cv::Point2f,3> q;
        std::array<cv::Point3f,3> m;
        for(int a=0;a<n-2;++a)for(int b=a+1;b<n-1;++b)for(int c=b+1;c<n;++c){
            int l=0;
            for(int pos:{a,b,c}) {
                const auto& z=obs[group[pos]];
                q[l]={z.u,z.v};m[l++]={z.x,z.y,z.z};
            }
            if(std::abs((q[1]-q[0]).cross(q[2]-q[0]))<.002*double(w)*h)continue;
            ++work.solved;
            int sols=cv::solveP3P(m,q,k,cv::noArray(),rv,tv,cv::SOLVEPNP_AP3P);
            for(int which=0;which<sols;++which) {
                auto& t=tv[which];
                if(!finiteVec(t) || !finiteVec(rv[which]))continue;
                Mat R;cv::Rodrigues(rv[which],R);
                if(!((-(R.t()*t))[1]>level))continue;
                double score=0;
                const Mat P=k*R;const Vec shift=k*t;
                for(int idx:group)score+=std::max(0.,1.-error2(obs[idx],P,shift)/1225.);
                if(score>=7.)local.push_back({R,t,score,0,region.ref});
            }
        }
        std::stable_sort(local.begin(),local.end(),[](const Seed& a,const Seed& b){return a.score>b.score;});
        for(int idx=0;idx<std::min<int>(3,local.size());++idx){
            local[idx].rank=idx;seeds.push_back(local[idx]);
        }
    }
    std::stable_sort(seeds.begin(),seeds.end(),[](const Seed& a,const Seed& b){return a.score>b.score;});
    work.budget=int(seeds.size());
    for(int i=0;i<std::min<int>(12,seeds.size());++i)polish(work,seeds[i],k,level,w,h);
    std::stable_sort(work.options.begin(),work.options.begin()+work.size,[](const auto& a,const auto& b){return priority(a)>priority(b);});
}
}
