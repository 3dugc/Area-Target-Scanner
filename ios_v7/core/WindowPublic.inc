void Window::State::propose(Estimate& e,const Info& unit) {
    const Delta v=diff(T[n-1],e.baseline.pose);
    const double angle=cv::norm(part(v,0))/rad,shift=cv::norm(part(v,3));
    e.degrees=angle;e.shift=shift;
    if(!(angle<=3.5 && shift<=.12)){e.reason=Reason::TooLarge;return;}
    const double s=std::min({.5,.05/std::max(1.e-12,shift),1.5/std::max(1.e-12,angle)});
    const Pose candidate=step(v*s)*e.baseline.pose;
    const Delta raw=diff(candidate,cameras[n-1]->raw);
    Info sigma=unit*144.;
    for(int i=0;i<6;++i)sigma(i,i)+=squared(i<3?.07*rad:.0015);
    Delta solved;
    if(!proper(candidate)|| !cv::solve(sigma,raw,solved,cv::DECOMP_CHOLESKY)){
        e.reason=Reason::Numerical;return;
    }
    e.cost=raw.dot(solved);
    if(!(e.cost>=0. && e.cost<=36. && cv::norm(part(raw,3))<=.12000001 &&
        cv::norm(part(raw,0))<=3.500001*rad)){
        e.reason=Reason::Prior;return;
    }
    e.camera=candidate;e.reason=Reason::Updated;
}
Window::Window():state_(new State){}
Window::~Window()=default;
void Window::clear() noexcept {
    state_->seed.clear();
    state_->clearPackets();
}
size_t Window::bytes() noexcept {return sizeof(Window)+sizeof(State);}
Estimate Window::ingest(const Input& in,Calibration calibration,const Packet& packet) {
    auto& s=*state_;
    Estimate e{};
    e.baseline=s.seed.ingest(in);
    e.camera=e.baseline.pose;
    if(e.baseline.reset)s.clearPackets();
    const Decision d=e.baseline.decision;
    if(!in.unit || !in.world || !in.visual ||
      (d!=Decision::Visual && d!=Decision::Fused && d!=Decision::Inconsistent))return e;
    if(packet.count==0)return e;
    if(!validCalibration(calibration) || packet.count<16 || packet.count>capacity) {
        e.reason=Reason::Invalid;return e;
    }
    for(int i=0;i<packet.count;i++)if(!validObservation(packet.features[i])){
        e.reason=Reason::Invalid;return e;
    }
    const Frame x{in.capture,*in.world,*in.visual,calibration,packet};
    e.frames=s.gather(x);
    if(!s.prepare(e.shared)){
        s.clearPackets();e.reason=Reason::Invalid;return e;
    }
    if(e.frames<2 || e.shared<8)e.reason=Reason::NotEnoughShared;
    else{
        s.T[s.n-1]=e.baseline.pose;
        if(s.solve())s.propose(e,*in.unit);
        else e.reason=Reason::Numerical;
    }
    // No feedback: adding a raw image measurement can never turn a miss into a hit.
    s.push(x);
    return e;
}
