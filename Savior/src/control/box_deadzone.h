#pragma once
#include <algorithm>
#include <cmath>

namespace control {
// A small release margin prevents detection noise from toggling an axis at the
// boundary. Both entry and release remain clipped to the current target box.
class BoxAxisDeadzone {
public:
    void reset() { held_ = false; enabled_ = false; }
    bool enabled() const { return enabled_; }
    double low() const { return low_; }
    double high() const { return high_; }
    bool resolve(double cross, double anchor, double start, double extent, float percent) {
        if (!(percent > 0.0f) || !(extent > 0.0) || !std::isfinite(cross) ||
            !std::isfinite(anchor) || !std::isfinite(start) || !std::isfinite(extent)) {
            reset(); return false;
        }
        const double center = std::clamp(anchor, start, start + extent);
        double radius = extent * std::clamp(double(percent), 0.0, 100.0) * 0.01;
        if (held_) radius += std::min(2.0, radius * 0.2);
        low_=std::max(start,center-radius);high_=std::min(start+extent,center+radius);enabled_=true;
        held_ = cross >= low_ && cross <= high_;
        return held_;
    }
private:
    bool held_ = false;
    bool enabled_ = false;
    double low_=0,high_=0;
};
}
