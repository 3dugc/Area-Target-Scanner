#pragma once
#include "final_geometry.h"
#include "joint_pool.h"
#include <opencv2/imgproc.hpp>
#include <map>
#include <numeric>

// A visual-only recovery path. Never reads the trajectory or any previous returns.
namespace rescue {
struct Match {
    cv::Point2f image, ref;
    cv::Point3f object;
    float ratio;
    int kf;
    bool strict = false;
};
using Group = std::vector<Match>;
struct Result {
    int count = 0;
    int keyframe = -1;
    double rmse = 0;
    cv::Mat rotation, translation;
    int seedCount = 0, seedSize = 0;
};

inline bool finite(const Match& m) {
    return std::isfinite(m.ratio) && m.ratio >= 0 && m.ratio < .91f &&
        std::isfinite(m.image.x) && std::isfinite(m.image.y) &&
        std::isfinite(m.ref.x) && std::isfinite(m.ref.y) &&
        std::isfinite(m.object.x) && std::isfinite(m.object.y) && std::isfinite(m.object.z);
}

template<class Ref>
void collect(std::vector<Group>& groups, int id, const Ref& ref,
             const std::vector<cv::KeyPoint>& keys,
             const std::vector<std::vector<cv::DMatch>>& forward,
             const std::vector<std::vector<cv::DMatch>>& reverse) {
    if (groups.size() >= 96) return;
    Group g;
    for (const auto& row : forward) {
        if (row.size() < 2) continue;
        const auto& m = row.front();
        const size_t i = m.queryIdx, j = m.trainIdx;
        if (i >= keys.size() || j >= reverse.size() ||
            j >= ref.points2d.size() || j >= ref.points3d.size()) continue;
        const auto& back = reverse[j];
        if (back.size() < 2 || back[0].trainIdx != m.queryIdx ||
            m.distance >= row[1].distance || m.distance >= back[1].distance) continue;
        // Symmetric ambiguity. No comparison of raw ORB and AKAZE Hamming distances.
        const float ratio = 2*m.distance / (row[1].distance + back[1].distance);
        Match p{keys[i].pt, ref.points2d[j], ref.points3d[j], ratio, id,
                m.distance < .75f*std::min(row[1].distance,back[1].distance)};
        if (finite(p)) g.push_back(p);
    }
    if (g.size() > 256) {
        std::stable_sort(g.begin(), g.end(), [](auto& a, auto& b){return a.ratio < b.ratio;});
        g.resize(256);
    }
    if (!g.empty()) groups.push_back(std::move(g));
}

struct Seed {
    Group points;
    double strength = 0;
};

// Nearby correspondences on a patch often preserve direction and approximate
// scale. This is a ranking cue only. Pose acceptance still uses metric XYZ.
inline Seed rank(const Group& g) {
    Group a = g;
    std::stable_sort(a.begin(),a.end(),[](auto& p,auto& q){return p.ratio < q.ratio;});
    if (a.size()>90) a.resize(90);
    std::vector<double> votes(a.size());
    for (size_t i=0;i<a.size();++i) for(size_t j=0;j<i;++j) {
        const auto q=a[i].image-a[j].image, p=a[i].ref-a[j].ref;
        const auto d=q.dot(q), e=p.dot(p), dot=q.dot(p);
        if(d>24*24 && d<700*700 && e>.25*d && e<4*d && dot>.94*std::sqrt(double(d)*e)) {
            votes[i]+=1-a[j].ratio;
            votes[j]+=1-a[i].ratio;
        }
    }
    std::vector<size_t> order(a.size());
    std::iota(order.begin(),order.end(),0);
    auto cost=[&](size_t i){return a[i].ratio-.08*votes[i];};
    std::stable_sort(order.begin(),order.end(),[&](size_t i,size_t j){return cost(i)<cost(j);});
    Seed s;
    for(size_t i:order) {
        if(s.points.size()==48) break;
        if(s.points.size()<8) s.strength+=1-cost(i);
        s.points.push_back(a[i]);
    }
    return s;
}

inline double squaredError(const Match& m,const cv::Matx34d& projection) {
    const auto& o=m.object;
    const auto h=projection*cv::Vec4d(o.x,o.y,o.z,1);
    if (!(h[2]>.05)) return INFINITY;
    const double x=h[0]/h[2]-m.image.x, y=h[1]/h[2]-m.image.y;
    return x*x+y*y;
}

inline cv::Matx34d projection(const cv::Mat& k,const cv::Mat& r,const cv::Mat& t) {
    cv::Mat rotation, extrinsic;
    cv::Rodrigues(r,rotation);
    cv::hconcat(rotation,t,extrinsic);
    return cv::Mat(k*extrinsic);
}

// Independent support is counted only once per local image patch and 3D point.
inline Group support(const std::vector<Group>& groups,const cv::Matx34d& p) {
    std::vector<std::pair<double,const Match*>> hits;
    for(const auto& g:groups) for(const auto& m:g) {
        double error=squaredError(m,p);
        if(error<100) hits.emplace_back(error,&m);
    }
    std::stable_sort(hits.begin(),hits.end(),[](auto& a,auto& b){return a.first<b.first;});
    Group unique;
    for(auto& hit:hits) {
        const Match& m=*hit.second;
        if(std::any_of(unique.begin(),unique.end(),[&](const auto& old){
            const auto q=m.image-old.image;
            const auto x=m.object-old.object;
            return q.dot(q)<36 || x.dot(x)<.005*.005;
        })) continue;
        unique.push_back(m);
        if(unique.size()==256) break;
    }
    return unique;
}

// Linearize projections under a left perturbation of camera coordinates.
// Translation is a nuisance parameter. Use the rotational block of the
// full inverse, not the inverse of the rotation-only information matrix.
inline bool constrained(const Group& points, const cv::Mat& k,
                        const cv::Mat& rotation, const cv::Mat& translation) {
    cv::Matx<double,6,6> information = cv::Matx<double,6,6>::zeros();
    const cv::Matx33d R = rotation;
    const cv::Vec3d t = translation;
    for (const auto& m : points) {
        const auto& o = m.object;
        const auto c = R*cv::Vec3d(o.x,o.y,o.z)+t;
        if (!(c[2]>.05)) return false;
        const double iz=1/c[2], x=c[0]*iz, y=c[1]*iz;
        const auto dx=k.at<double>(0,0)*cv::Vec<double,6>(-x*y,1+x*x,-y,iz,0,-x*iz);
        const auto dy=k.at<double>(1,1)*cv::Vec<double,6>(-1-y*y,x*y,x,0,iz,-y*iz);
        information += dx*dx.t() + dy*dy.t();
    }
    bool ok=false;
    const auto inv=information.inv(cv::DECOMP_CHOLESKY,&ok);
    constexpr double sigmaPixels=5, maxAngle=1.0*CV_PI/180;
    const double variance=sigmaPixels*sigmaPixels*(inv(0,0)+inv(1,1)+inv(2,2));
    return ok && variance>=0 && variance<=maxAngle*maxAngle;
}

inline Result recover(const std::vector<Group>& groups,const cv::Mat& k,int width,int height) {
    Result best;
    if (groups.size()<2 || width<1 || height<1 || k.type()!=CV_64F ||
        k.rows!=3 || k.cols!=3 || !cv::checkRange(k) || k.at<double>(0,0)<=0 || k.at<double>(1,1)<=0)
        return best;
    std::vector<Seed> seeds;
    std::set<int> ids;
    for(const auto& g:groups) {
        if(g.empty()) continue;
        ids.insert(g.front().kf);
        for(auto& m:g) if(!finite(m) || m.kf!=g.front().kf) return best;
        if(g.size()>=8) seeds.push_back(rank(g));
    }
    if(ids.size()<2) return best;
    std::stable_sort(seeds.begin(),seeds.end(),[](auto& a,auto& b){return a.strength>b.strength;});
    const size_t budget=seeds.empty() || seeds.front().strength<5 ? 3 : 16;
    if(seeds.size()>budget) seeds.resize(budget);
    for(const auto& seed:seeds) {
        std::vector<cv::Point3f> obj;
        std::vector<cv::Point2f> img;
        auto fill=[&](const Group& points){
            obj.clear(); img.clear();
            for(const auto& m:points){obj.push_back(m.object);img.push_back(m.image);}
        };
        fill(seed.points);
        cv::Mat r,t,il;
        if(!cv::solvePnPRansac(obj,img,k,cv::noArray(),r,t,false,256,10,.99,il,cv::USAC_PROSAC) ||
           il.rows<8 || il.rows<.15*obj.size() || !final_geometry::validInlierIndices(il,obj.size())) continue;
        Group inliers;
        for(int step=0;step<=2;++step) {
            inliers=support(groups,projection(k,r,t));
            if(inliers.size()<12) break;
            fill(inliers);
            if(step<2 && !cv::solvePnP(obj,img,k,cv::noArray(),r,t,true,cv::SOLVEPNP_ITERATIVE)) {
                inliers.clear();
                break;
            }
        }
        if(inliers.size()<20 || int(inliers.size())<=best.count) continue;
        const auto p=projection(k,r,t);
        int retained=0;
        for(const auto& m:seed.points) if(squaredError(m,p)<100) ++retained;
        if(retained<10 || retained<.15*seed.points.size()) continue;
        std::map<int,int> counts;
        for(const auto& m:inliers) ++counts[m.kf];
        // In addition to the ranked seed, require independent *unique* support
        // on two references and some unambiguous descriptor matches.
        if(std::count_if(inliers.begin(),inliers.end(),[](auto& m){return m.strict;})<2 ||
           std::none_of(counts.begin(),counts.end(),[](auto& c){return c.second>=8;}) ||
           std::count_if(counts.begin(),counts.end(),[](auto& c){return c.second>=4;})<2 ||
           !joint_pool::spatiallyDistributed(img,width,height)) continue;
        std::vector<cv::Point2f> hull;
        cv::convexHull(img,hull);
        if(cv::contourArea(hull)<.035*width*height) continue;
        cv::Mat indices(int(obj.size()),1,CV_32S);
        std::iota(indices.ptr<int>(),indices.ptr<int>()+indices.rows,0);
        const auto final=final_geometry::validatePnP(true,obj,img,k,r,t,indices,12);
        if(!final.accepted || final.rmse>6 || !constrained(inliers,k,final.rotation,t)) continue;
        best={int(inliers.size()),seed.points.front().kf,final.rmse,final.rotation,t.clone(),
              retained,int(seed.points.size())};
    }
    return best;
}
} // namespace rescue
