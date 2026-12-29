#pragma once
#include "Mix.h"
#include "Correction.h"
#include "TrackSample.h"

namespace atx::robust {
struct Result {
    double pose[16]{};
    // 0 absent, 1 sparse, 2 numerical failure, 3 too far, 4 low evidence, 5 accepted.
    int reason=0, observations=0, before=0, after=0;
    double shift=0,turn=0,angle=0,prior=0,score=0;
};
Result polish(const mix::Cache&,const double* pose,double fx,double fy,double cx,double cy);
}

namespace atx::robust {
struct Fits { Result primary,feedback; bool haveCov=false; double unit[36]{}; bundle::Packet packet; int check=0; double updated[16]{},shift=0,deg=0; };
Fits optimize(const Route&,const mix::Cache&,const double*,bool,const float*,const float*,int,int,int,
              double,double,double,double,const refinement::Table* enabled=nullptr);
}
