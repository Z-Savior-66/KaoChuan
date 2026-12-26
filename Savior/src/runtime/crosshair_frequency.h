#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace runtime {
// Called under the color-processing lock. All searches, including forced ones,
// consume the same budget; a late worker never makes up time on duplicate images.
class CrosshairFrequency {
public:
    void noteInference(int64_t nowNs) {
        if (lastInference_ && nowNs > lastInference_) {
            const double dt = double(nowNs - lastInference_) / 1e9;
            if (dt < 0.5)
                interval_ = interval_ ? interval_ * 0.9 + dt * 0.1 : dt;
            else interval_ = 0;
        }
        lastInference_ = nowNs;
    }
    double targetHz(double multiplier, bool forceEveryFrame, int fallbackFps) const {
        multiplier = std::isfinite(multiplier) ? std::clamp(multiplier, 0.1, 16.0) : 1.0;
        if (forceEveryFrame) multiplier = std::max(1.0, multiplier);
        const double fps = interval_ > 0 ? 1.0 / interval_ : (fallbackFps > 0 ? fallbackFps : 60);
        return std::clamp(fps * multiplier, 1.0, 10000.0);
    }
    bool due(int64_t nowNs, double targetHz) const {
        // Allow small capture-clock jitter without skipping every other frame
        // when the requested rate equals the camera rate.
        return !nextSearchNs_ || double(nowNs) + 0.05e9 / targetHz >= nextSearchNs_;
    }
    void searched(int64_t nowNs, double targetHz) {
        const double period = 1e9 / targetHz;
        nextSearchNs_ = nextSearchNs_ ? std::clamp(nextSearchNs_ + period,
            double(nowNs) + period * 0.5, double(nowNs) + period * 1.5) : double(nowNs) + period;
    }
    void resetSearch() { nextSearchNs_ = 0; }
private:
    int64_t lastInference_ = 0;
    double interval_ = 0, nextSearchNs_ = 0;
};
}
