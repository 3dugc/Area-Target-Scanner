#pragma once
#include <array>
#include "XRoute.h"
#include "Triplet.h"
namespace atx::expand {
struct Hint {
    Candidate c;
    int votes0=0,votes1=0,cells=0,part=0,view=-1;
    double area=0;
};
struct FloorHint {
    Candidate c;
    int rank=0,highRefs=0;
    double area=0;
};
struct Pool {
    Search search;
    std::array<FloorHint,16> floor{};
    int floors=0,modes=0;
    std::array<Hint,5> hints{};
    int size=0,attempts=0;
    float level=0;
};
}
