#pragma once
#include "XRoute.h"
#include <cstdint>
#include <vector>

namespace atx::mix {
struct Pair {
    float x, y, X, Y, Z, ratio;
    int ref;
    int mapRow=-1,feature=-1;
};
struct Cache { std::vector<Pair> points,witness; bool force=false; };
// Borrowed, immutable buffers from a verified map. Ascending reference IDs.
struct Map {
    int count;
    const int* ids;
    const float* xyz;
    const uint8_t* desc;
};
// Optional precomputed current frame ORB (the same full-size CLAHE+ORB as v7).
struct Orb {
    int count;
    const float* xy;
    const uint8_t* desc;
};
struct Result {
    Candidate best;
    bool attempted=false,stable=false;
    int folds=0,localCells=0;
    double maxShift=0,maxDeg=0,hold90=0;
    int orb=0,strict=0,main=0,extra=0,cells=0,votes[3]={};
    double area=0;
};
bool eligible(const Response& a,const Response& b);
// Only after both estimates, native ORB and all earlier recovery choices failed.
// If orb is null, run ORB on the packed original image. No AR or previous frame.
Result recover(const Response& a,const Response& b,const Cache& main,const Cache& extra,
               const Map& map,const uint8_t* gray,int w,int h,double fx,double fy,double cx,double cy,
               const Orb* orb=nullptr);
}
