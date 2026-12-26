#pragma once

#include "types.h"
#include "prediction_parameters.h"
#include <algorithm>
#include <cmath>

namespace control {

inline constexpr float kMaxLeadHalfBox = kMaxPredictionStrength;

enum class PidAlgorithm { Classic = 0, Observed = 1, ClassicTest = 2, BallisticObserved = 3, PredictiveObserved = 4 };
inline constexpr int kPidAlgorithmCount = 5;
inline int cleanPidAlgorithm(int value) {
    return value >= 0 && value < kPidAlgorithmCount ? value : int(PidAlgorithm::Classic);
}
// Retired IDs remain valid storage keys, never runnable selections.
inline int runnablePidAlgorithm(int value){
    if(value==int(PidAlgorithm::PredictiveObserved))return value;
    return value==int(PidAlgorithm::Observed)||value==int(PidAlgorithm::BallisticObserved)
        ?int(PidAlgorithm::Observed):int(PidAlgorithm::ClassicTest);
}

// Direct-output branch recovered from 0xAED20 and 0x15917D..0x15A530.
// Based on the user-requested second-port baseline. Later authorized changes
// include D/I/deadzone stabilization and (2026-10-03) removal of the extra FF
// filter, calibrated self-motion and shared saturation reporting. Further
// formula changes still require explicit authorization.
// Values are in image pixels until the final segment division and rounding.
struct RecoveredPidConfig
{
    // Classic preserves the current path; Observed restores the 2026-10-26 PID.
    int algorithm = int(PidAlgorithm::Classic);
    // Used by the outer following compensator, never by the PID formula.
    float followX = 0.0f, followY = 0.0f;
    // Explicit horizontal lead, 0..100 multiples of half the tracked box width.
    float leadHalfBox = 0.0f;
    PredictionParameters prediction;
    // Universal size-based prediction, only used by BallisticObserved.
    float ballisticStrength = 1.0f;
    float ballisticMaxTimeMs = 750.0f;
    float ballisticMaxOffsetPercent = 50.0f;
    // -1 is an in-memory legacy default; persisted/UI values are independent.
    float ballisticStrengthY = -1.0f;
    float ballisticMaxTimeMsY = -1.0f;
    float ballisticMaxOffsetPercentY = -1.0f;
    float ballisticRevision = 2.0f;
    float kpX = 0.4f, kiX = 0.02f, kdX = 0.12f;
    float kpY = 0.4f, kiY = 0.02f, kdY = 0.12f;
    float deadzoneX = 5.0f, deadzoneY = 5.0f;
    // Free-wiggle radius as a percentage of current box width/height (0-100).
    // The controller clips the zone around its final control anchor to that box and
    // passes per-axis membership to update; these are never fixed pixel radii.
    float hardDeadzoneX = 0.0f, hardDeadzoneY = 0.0f;
    // FF input is selected track velocity with successful-move feedback.
    float feedforwardX = 0.0f, feedforwardY = 0.0f;
    // Measured image pixels per successful mouse count, independently per bank.
    float motionPixelsPerCountX = 0.91f, motionPixelsPerCountY = 0.91f;
    // Send-to-image lag in the capture timestamp domain; -1 keeps the legacy window.
    float motionDelayMs = -1.0f;
    float smoothMaxPixel = 50.0f;
    bool segmentEnabled = false;
    float segment = 3.0f;
    bool skipDeadzone = false;
    bool preserveIntegralOnReverse = false;
    bool maskX = false, maskY = false;
};

inline void enforceBallisticGains(RecoveredPidConfig& p) {
    if(p.algorithm==int(PidAlgorithm::BallisticObserved))p.kiX=p.kiY=p.kdX=p.kdY=0;
}

inline RecoveredPidConfig resolvedBallisticAxes(RecoveredPidConfig p) {
    const auto clean=[](float value,float inherited,float maximum){
        if(value==-1.f)value=inherited;
        return std::isfinite(value)?std::clamp(value,0.f,maximum):0.f;
    };
    p.ballisticStrengthY=clean(p.ballisticStrengthY,p.ballisticStrength,5);
    p.ballisticMaxTimeMsY=clean(p.ballisticMaxTimeMsY,p.ballisticMaxTimeMs,2000);
    p.ballisticMaxOffsetPercentY=clean(p.ballisticMaxOffsetPercentY,p.ballisticMaxOffsetPercent,100);
    return p;
}

inline RecoveredPidConfig simpleBallisticProfile(RecoveredPidConfig p){
    p=resolvedBallisticAxes(p);
    if(p.ballisticRevision<2){
        if(p.ballisticMaxTimeMs<=0||p.ballisticMaxOffsetPercent<=0)p.ballisticStrength=0;
        if(p.ballisticMaxTimeMsY<=0||p.ballisticMaxOffsetPercentY<=0)p.ballisticStrengthY=0;
    }
    p.ballisticRevision=2;
    return p;
}

struct RecoveredPidStep
{
    Counts counts{};
    Vec2 pid{};
    Vec2 afterDeadzone{};
    Vec2 beforeRounding{};
    Vec2 carry{};
    Vec2 integral{};
    Vec2 derivativeRaw{};
    Vec2 feedforward{};
    Vec2 saturation{}; // Sign of the actual pre-clip output; zero if not limited.
};

struct RecoveredPidDynamics { Vec2 derivativeError{}; };

class RecoveredPid
{
public:
    void setConfig(const RecoveredPidConfig& config);
    const RecoveredPidConfig& config() const { return config_; }
    RecoveredPidStep update(Vec2 error, Vec2 trackedFeedforward, double dtSec,
                            bool inHardDeadzoneX = false, bool inHardDeadzoneY = false,
                            const RecoveredPidDynamics* dynamics = nullptr);
    void reset();
    void resetIntegral();
    void resetAxes(bool x, bool y);
    void seedDerivativeAfterPause() { seedResetX_ = seedResetY_ = true; }

private:
    RecoveredPidConfig config_{};
    float integralX_ = 0.0f, integralY_ = 0.0f;
    float previousX_ = 0.0f, previousY_ = 0.0f;
    float carryX_ = 0.0f, carryY_ = 0.0f;
    // Low-pass state for the always-on filtered derivative.
    float dFilterX_ = 0.0f, dFilterY_ = 0.0f;
    bool configured_ = false;
    bool skipOutputOnce_ = false;
    bool seedResetX_ = false, seedResetY_ = false;
};

} // namespace control
