#pragma once
#include <memory>
#include <string>
#include <vector>
namespace atx {
struct Candidate {
    bool accepted = false;
    int pairs = 0, trials = 0, n = 0, quality = 0, strong = 0, off = 0, seed = 0;
    double rms = 0, angle = 0, pose[16] = {};
};
struct Response {
    bool accepted = false;
    int selected = 0, inliers = 0;
    double angle = 0, pose[16] = {};
    bool retry = false;
    bool deferred = false; // only after an unsuccessful ORB call
    Candidate first, second;
    // Proposals are not localizations. Verify with a separate ORB fit.
    int proposals=0;
    double guesses[48]={};
};
namespace mix { struct Cache; }
namespace expand { struct Pool; }
class Route {
    // Mapped data must be immutable for the lifetime of this Route.
    std::shared_ptr<const void> mapping_;
    const int* mapIds_=nullptr;
    const float *mapXYZ_=nullptr, *mapDesc_=nullptr;
    int count_=0;
    bool wider_=false;
    float minHeight_=0;
    std::vector<int> ids_;
    std::vector<float> xyz_, descriptors_;
public:
    explicit Route(const std::string& path, bool compact=false, bool wider=false);
    Route(const Route&)=delete;
    Route& operator=(const Route&)=delete;
    // Pixel coordinates in the full-size, unrotated query. Only accepted
    // outputs carry a row-major optical-camera-from-scan transform.
    Candidate project(const float* xy,const float* desc,int count,int width,int height,
                      double fx,double fy,double cx,double cy,const double* pose,int radius,mix::Cache* gather=nullptr) const;
    Response estimate(const float* xy,const float* desc,int count,int width,int height,
                      double fx,double fy,double cx,double cy,bool allowDeferred=false,bool allowElevated=false,mix::Cache* stash=nullptr,expand::Pool* extra=nullptr) const;
};
}
