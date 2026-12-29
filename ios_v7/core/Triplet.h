#pragma once
#include "XRoute.h"
#include <vector>
#include <array>
namespace atx::expand {
struct Ray {
    float u,v,x,y,z,ratio,weight;
    int query,ref;
};
struct Mode {
    Candidate c;
    std::vector<int> kept;
    int rank=0,views=0,cells=0,key=0;
    double score=0,area=0.;
};
struct Search {
    std::vector<Ray> rays;
    std::array<Mode,6> options{};
    int considered=0,solved=0,tested=0,size=0,refits=0,budget=0;
    bool conflict=false;
    int orbHigh=0,orbStrong=0,orbViews=0,max=0;
};
bool crossCheck(const Mode&,const Search&,float,const double*,double,double,double,double);
void probe(Search&,float,int,int,double,double,double,double);
}
