#pragma once
#include "TrackSample.h"
#include "PoseFilter.h"
#include <memory>
namespace atx::bundle {
struct Calibration { double fx,fy,cx,cy; };
enum class Reason : int {
    NoEvidence=0, NotEnoughShared=1, Numerical=2, TooLarge=3, Prior=4, Updated=5, Invalid=6
};
struct Estimate {
    measurement::Output baseline;
    measurement::Pose camera;
    Reason reason=Reason::NoEvidence;
    int frames=0,shared=0;
    double shift=0.,degrees=0.,cost=0.;
};
// One instance per map & AR epoch. No images or descriptor data are retained.
// ingest() is called serially, once per delivered capture in chronological order.
class Window {
public:
    Window();
    ~Window();
    Window(const Window&)=delete;
    Window& operator=(const Window&)=delete;
    void clear() noexcept;
    Estimate ingest(const measurement::Input&,Calibration,const Packet&);
    static size_t bytes() noexcept;
private:
    struct State;
    std::unique_ptr<State> state_;
};
}
