// Included inside namespace atx::mix. This is an independent path for partial views.
// No hold-out result may change an already valid estimate.
bool spatialCheck(const Group& group,const Support& pass,int endOrb,int endAux,
        const KMat& k,const KMat& R,const V3& t,int w,int h,Result& z) {
    auto& c=z.best;
    if(c.n<100 || c.off<20 || c.rms>6 || c.angle>.4 || z.area<.05 ||
        z.orb<24 || z.strict<8 || z.extra<20 || z.main<20 || c.quality<24 ||
        z.votes[2]<8 || z.cells>=4 || z.cells<2)return false;
    // Normalize to the actual observed extent. A large spread in both directions is mandatory.
    const auto extent=cv::boundingRect(pass.image);
    if(extent.width<.12*w || extent.height<.12*h)return false;
    std::map<int,std::vector<int>> held;
    std::array<int,16> local{};
    for(int i=0;i<c.n;++i) {
        int j=pass.kept[i];auto& p=group.pairs[j];
        double u=(p.xy.x-extent.x)/extent.width,v=(p.xy.y-extent.y)/extent.height;
        int col=std::min(3,std::max(0,int(u*4))),row=std::min(3,std::max(0,int(v*4)));
        ++local[row*4+col];
        held[-4+(col/2)+(row/2)*2].push_back(i);
        held[j<endOrb?-5:(j<endAux?-6:-7)].push_back(i);
        held[p.ref].push_back(i);
    }
    z.localCells=int(std::count_if(local.begin(),local.end(),[](int n){return n>=3;}));
    if(z.localCells<8)return false;
    V3 center=-R.t()*t;
    int refs=0,regions=0;
    for(auto& part:held) {
        if(part.second.size()<8)continue;
        if(part.first>=0)++refs;
        else if(part.first>=-4)++regions;
        Image y;Object x;
        int cursor=0;
        for(int i=0;i<c.n;++i){
            if(cursor<int(part.second.size()) && part.second[cursor]==i){++cursor;continue;}
            y.push_back(pass.image[i]);x.push_back(pass.object[i]);
        }
        if(x.size()<40)return false;
        // Initialize without the all-point solution, then refine on the retained support.
        V3 rv,tv;KMat rot;
        if(!cv::solvePnP(x,y,k,cv::noArray(),rv,tv,false,cv::SOLVEPNP_EPNP))return false;
        if(!cv::solvePnP(x,y,k,cv::noArray(),rv,tv,true,cv::SOLVEPNP_ITERATIVE))return false;
        cv::Rodrigues(rv,rot);
        auto rel=rot.t()*R;
        double shift=cv::norm(rot.t()*tv+center);
        double turn=std::atan2(cv::norm(rel-rel.t())/std::sqrt(8.),(cv::trace(rel)-1.)*.5)*180./CV_PI;
        std::vector<double> errors;
        for(int i:part.second){
            auto& m=pass.object[i];auto& q=pass.image[i];
            V3 p=k*(rot*V3(m.x,m.y,m.z)+tv);
            if(!(p[2]>.05))return false;
            double e=std::hypot(p[0]/p[2]-q.x,p[1]/p[2]-q.y);
            if(!std::isfinite(e))return false;
            errors.push_back(e);
        }
        std::sort(errors.begin(),errors.end());
        z.maxShift=std::max(z.maxShift,shift);
        z.maxDeg=std::max(z.maxDeg,turn);
        z.hold90=std::max(z.hold90,errors[errors.size()*9/10]);
        ++z.folds;
        if(!std::isfinite(shift+turn))return false;
    }
    return refs>=3 && regions>=3 && z.folds>=9 && z.maxShift<=.1 && z.maxDeg<=2. && z.hold90<=12.;
}
