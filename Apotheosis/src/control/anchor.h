#pragma once

#include "types.h"
#include "aim_regions.h"
#include <algorithm>
#include <cmath>

namespace control {

struct AimPointConfig
{
    double yOffset = 0.5;
    double yOffsetMax = 0.5;
    uint64_t randomSeed = 0;
    double xOffset = 0.5;
    double xOffsetMax = 0.5;
    bool nearestY = false, regionsEnabled = false;
    int motionMode = 0; // 0: off, 1: Y, 2: X, 3: XY.
    double motionSpeedPercent = 25.0; // Peak speed, percentage of the interval per second.
    std::vector<AimRegion> regions;
    int regionSwitchDelayMs = 0; // 0: keep the initial sample for the target lock.
    double regionSwitchSpeedPercent = 100.0;
    bool pixelX = false, pixelY = false;
    double pixelXMin = 0, pixelXMax = 0, pixelYMin = 0, pixelYMax = 0;
    bool operator==(const AimPointConfig&) const = default;
};

inline int cleanAimMotionMode(int mode) { return mode >= 0 && mode <= 3 ? mode : 0; }
inline double cleanAimPixelOffset(double value) {
    return std::isfinite(value) ? std::clamp(value,-4096.,4096.) : 0.;
}
inline double cleanAimMotionSpeed(double speed) {
    return std::isfinite(speed) ? std::clamp(speed,1.0,200.0) : 25.0;
}
struct AimPointMotionResult {
    Vec2 point{};
    bool x = false, y = false;
};

// Local coordinates keep the chosen part stable as the box moves/resizes.
// Each random leg has zero velocity/acceleration at both ends.
class AimPointMotion {
public:
    void reset() { *this = AimPointMotion{}; }
    void pause() { paused_ = true; }
    AimPointMotionResult update(Vec2 base, Vec2 center, const Box& box,
        const AimPointConfig& cfg, uint64_t sampleIndex, double dtSec);
private:
    void nextLeg();
    bool ready_ = false, disk_ = false, paused_ = false;
    int mode_ = 0;
    uint64_t seed_ = 0, leg_ = 0;
    double speed_ = .25, elapsed_ = 0, duration_ = 1;
    Vec2 from_{}, to_{}, current_{};
    Vec2 diskLow_{-1,-1}, diskHigh_{1,1};
};

// Dwell and travel use separate clocks. Coordinates remain relative to the
// moving box, so a region transition adds no lag to target tracking.
class AimRegionCycle {
public:
    void reset(){*this=AimRegionCycle{};}
    void pause(){paused_=true;}
    bool travelling()const{return travel_;}
    uint64_t sample(uint64_t initial,const AimPointConfig& cfg,double dtSec);
    AimPointMotionResult update(Vec2 point,const Box& box,double dtSec);
private:
    bool ready_=false,enabled_=false,paused_=false,travel_=false,startTravel_=false;
    uint64_t initial_=0,index_=0;
    int delay_=0;
    double speed_=100,wait_=0,elapsed_=0,duration_=0;
    Vec2 current_{},from_{},to_{};
    std::vector<AimRegion> regions_;
};

// The caller keeps sampleIndex unchanged for the lifetime of a target lock.
Vec2 computeAnchor(const Vec2& filteredCenter, const Box& box,
                   const AimPointConfig& cfg, uint64_t sampleIndex, const Vec2* cross = nullptr);

Vec2 anchorFromOffset(const Vec2& filteredCenter, const Box& box, double yOffset);

}
