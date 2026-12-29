#pragma once
#include "AreaTargetV7.h"
#include "XFeatCoreML.h"
#include "visual_localizer.h"
#include "GuidedOrb.h"
#include "LandmarkWindow.h"
#include "Correction.h"
#include "XRoute.h"
#include <array>
#include <cmath>
#include <memory>
#include <stdexcept>
#include <vector>

struct ATV7Context {
    std::unique_ptr<void, decltype(&XFeatCoreMLDestroy)> model{nullptr, XFeatCoreMLDestroy};
    std::unique_ptr<void, decltype(&go_destroy)> guided{nullptr, go_destroy};
    // Native ORB views borrow mapped storage owned by guided. Destroy them first.
    std::unique_ptr<void, decltype(&vl_destroy)> visual{nullptr, vl_destroy};
    std::unique_ptr<atx::Route> route;
    atx::refinement::Table corrections;
    atx::bundle::Window window;
    std::array<float, 2400> xy;
    std::array<float, 1200 * 64> descriptors;
};

inline void Need(bool ok, const char *message) {
    if (!ok) throw std::runtime_error(message);
}

template <class T> static bool Rigid(const T* p) {
    for (int i = 0; i < 16; ++i) if (!std::isfinite(p[i])) return false;
    for (int i = 0; i < 4; ++i)
        if (std::abs(p[12+i] - (i == 3 ? 1. : 0.)) > .0001) return false;
    for (int i = 0; i < 3; ++i) for (int j = 0; j < 3; ++j) {
        double s = 0;
        for (int k = 0; k < 3; ++k) s += double(p[4*k+i]) * p[4*k+j];
        if (std::abs(s - double(i == j)) > .001) return false;
    }
    double det = p[0]*(p[5]*p[10]-p[6]*p[9]) - p[1]*(p[4]*p[10]-p[6]*p[8])
               + p[2]*(p[4]*p[9]-p[5]*p[8]);
    return std::abs(det - 1) < .001;
}
