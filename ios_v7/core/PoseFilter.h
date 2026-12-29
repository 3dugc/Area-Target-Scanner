#pragma once
#include <opencv2/core.hpp>
#include <array>
#include <cstdint>

namespace atx::measurement {
using Mat=cv::Matx33d;
using Vec=cv::Vec3d;
using Info=cv::Matx<double,6,6>;
using Delta=cv::Vec<double,6>;
struct Pose {
    Mat R=Mat::eye();
    Vec t=Vec::all(0.);
    Pose inverse()const {return {R.t(),-(R.t()*t)};}
    Pose operator*(const Pose& b) const {return {R*b.R,R*b.t+t};}
};
enum class Decision : int {
    Lost=0, Visual=1, Fused=2, Unmeasured=3, Inconsistent=4, InvalidTracking=5,
    Stale=6, InvalidVisual=7, InvalidInfo=8, BadClock=9
};
struct Output {
    Pose pose;
    Decision decision=Decision::Lost;
    int used=0;
    bool reset=false;
    double shift=0,angle=0,cost=0;
};
struct Input {
    // Capture, arrival and epoch must refer to a common monotonic clock stream.
    // The caller changes epoch on any session, map, camera or tracking restart.
    uint64_t capture=0,arrival=0,epoch=0;
    const Pose* world=nullptr;   // world from optical camera, null for invalid tracking
    const Pose* visual=nullptr;  // optical camera from scan, null for no hit
    const Info* unit=nullptr;    // per-pixel visual covariance, null if unavailable
};
class Filter {
public:
    static constexpr uint64_t age=3000000000ULL;
    void clear() noexcept;
    Output ingest(const Input&);
private:
    struct Sample {
        uint64_t capture;
        Pose world,raw;
        Info covariance;
    };
    std::array<Sample,8> history_{};
    size_t head_=0,size_=0;
    uint64_t previous_=0,epoch_=0;
    bool active_=false;
    Pose last_;
    void push(const Sample&);
};
}
