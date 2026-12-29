#pragma once
#include "Internal.h"
#include <algorithm>
#include <cstring>
#include <limits>
#include <numeric>

namespace atx::reference {
using Vec = cv::Vec3d;
using Point = cv::Vec3f;

// A median BVH over the verified capture mesh. Index triangles instead of
// repacking vertices or materializing one ray/triangle matrix per image.
class Mesh {
    struct Box {
        Point low = Point::all(std::numeric_limits<float>::max());
        Point high = -low;
        uint32_t first = 0, count = 0, left = 0, right = 0;
        void expand(const Point& p) {
            for (int i=0; i<3; ++i) {
                low[i] = std::min(low[i], p[i]);
                high[i] = std::max(high[i], p[i]);
            }
        }
        bool intersects(const Vec& origin, const Vec& d, double limit) const {
            double lower = 0, upper = limit;
            for (int i=0; i<3; ++i) {
                if (std::abs(d[i]) < 1e-15) {
                    if (origin[i]<low[i] || origin[i]>high[i]) return false;
                } else {
                    const double a = (low[i]-origin[i])/d[i], b = (high[i]-origin[i])/d[i];
                    lower = std::max(lower, std::min(a,b));
                    upper = std::min(upper, std::max(a,b));
                    if (upper < lower) return false;
                }
            }
            return true;
        }
    };
    const uint8_t *vertices_, *faces_;
    std::vector<uint32_t> order_;
    std::vector<Box> boxes_;
    uint32_t index(uint32_t t, int corner) const {
        uint32_t i;
        std::memcpy(&i, faces_ + 12*t + 4*corner, 4);
        return i;
    }
    Point point(uint32_t t, int corner) const {
        Point p;
        std::memcpy(p.val, vertices_ + 16*index(t,corner), 12);
        return p;
    }
    uint32_t split(uint32_t start, uint32_t end) {
        auto slot = uint32_t(boxes_.size());
        boxes_.emplace_back();
        Box box;
        for (auto k=start; k<end; ++k)
            for (int c=0; c<3; ++c) box.expand(point(order_[k],c));
        if (end-start <= 12) {
            box.first = start;
            box.count = end-start;
        } else {
            auto extent = box.high-box.low;
            const int axis = int(std::max_element(extent.val, extent.val+3)-extent.val);
            const uint32_t mid = start+(end-start)/2;
            auto centroid = [&](uint32_t id) {
                return point(id,0)[axis]+point(id,1)[axis]+point(id,2)[axis];
            };
            std::nth_element(order_.begin()+start, order_.begin()+mid, order_.begin()+end,
                [&](uint32_t a,uint32_t b) { return centroid(a) < centroid(b); });
            box.left = split(start,mid);
            box.right = split(mid,end);
        }
        boxes_[slot] = box;
        return slot;
    }
    void trace(uint32_t slot,const Vec& o,const Vec& d,double& t) const {
        const auto& b=boxes_[slot];
        if (!b.intersects(o,d,t)) return;
        if (!b.count) {
            trace(b.left,o,d,t);
            trace(b.right,o,d,t);
            return;
        }
        for (uint32_t k=b.first; k<b.first+b.count; ++k) {
            const auto id=order_[k];
            const Vec a=point(id,0), e=Vec(point(id,1))-a, f=Vec(point(id,2))-a;
            const Vec h=d.cross(f), s=o-a;
            const double det=e.dot(h);
            if (std::abs(det)<1e-12) continue;
            const double u=s.dot(h)/det;
            if (u<0 || u>1) continue;
            const Vec q=s.cross(e);
            const double v=d.dot(q)/det;
            if (v<0 || v+u>1) continue;
            const double distance=f.dot(q)/det;
            if (distance>0 && distance<t) t=distance;
        }
    }
public:
    Mesh(const void* v,size_t n,const void* f,size_t m):
        vertices_(static_cast<const uint8_t*>(v)),faces_(static_cast<const uint8_t*>(f)) {
        Need(v && f && n>=3 && n<=4000000 && m && m<=2000000, "mesh size");
        for (uint32_t i=0; i<m; ++i) for (int c=0; c<3; ++c) {
            Need(index(i,c)<n,"mesh face index");
            const auto p=point(i,c);
            for (int axis=0; axis<3; ++axis) Need(std::abs(p[axis]) < 1e4,"mesh vertex");
        }
        order_.resize(m);
        std::iota(order_.begin(), order_.end(), 0);
        boxes_.reserve(m/3+2);
        split(0,uint32_t(m));
    }
    bool cast(const Vec& origin,const Vec& dir,Point& hit) const {
        double t = std::numeric_limits<double>::infinity();
        trace(0,origin,dir,t);
        if (!(std::isfinite(t) && t>.05)) return false;
        hit=origin+t*dir;
        return true;
    }
};
} // namespace atx::reference
