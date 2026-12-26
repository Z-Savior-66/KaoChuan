#include "recovered_pid.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace control {
namespace {

struct AxisTune
{
    float derivAlpha = 0.0f;     // low-pass coefficient for the D term (A)
    float deadzone = 0.0f;       // per-axis deadzone radius
    bool hardHold = false;      // membership in the controller's box-clipped zone
    bool boundedD = false;
    float feedforward = 0.0f;
    float integralCeiling = 0.0f;// decoupled integral authority limit (B)
    float satLimit = 0.0f;       // PID output clip = smoothMaxPixel (B)
};

// A: the derivative is low-pass filtered so kd is usable phase lead, not
//    amplified per-frame/dt jitter -> kp can go higher.
// B: conditional-integration anti-windup. When the output is already saturated
//    and integrating would push it further out, accumulation is SKIPPED (never
//    reversed) -- so it never injects an integral that opposes the proportional
//    term, and ki<=0 keeps the integral exactly zero (pure P). The ceiling is
//    decoupled from ki, so raising ki speeds correction without raising the
//    windup ceiling.
// D: inside the deadzone the integral bleeds toward zero so it settles on the
//    point instead of holding a value that nudges across it.
float axisPid(float error, float derivativeError, float kp, float ki, float kd, float dt,
              bool preserveIntegralOnReverse, const AxisTune& tune,
              float& integral, float& previous, float& dFilter, float& rawD)
{
    if (!preserveIntegralOnReverse && error * integral < 0.0f)
        integral = 0.0f;

    // Derivative first (the saturation test below needs the full output).
    rawD = kd * (derivativeError - previous) / dt;
    float dTerm = rawD;
    if (tune.derivAlpha > 0.0f) { dFilter += tune.derivAlpha * (rawD - dFilter); dTerm = dFilter; }
    else dFilter = rawD;
    previous = derivativeError;
    if (tune.boundedD && kp > 0.0f) {
        const float direction = std::copysign(1.0f, error);
        const float authority = std::abs(kp * error);
        dTerm = direction * std::clamp(direction * dTerm, -0.5f * authority, authority);
    }

    // The free-wiggle zone also lets the integral bleed, so nothing is wound up
    // to kick the crosshair the moment it leaves the zone.
    const bool inDeadzone = (tune.deadzone > 0.0f && std::abs(error) < tune.deadzone) ||
                            tune.hardHold;
    if (ki <= 0.0f)
    {
        integral = 0.0f; // pure-P tune: never any integral action
    }
    else if (inDeadzone)
    {
        integral *= std::exp(-dt / 0.05f); // bleed windup so the output settles
    }
    else
    {
        const float candidate = integral + ki * error * dt;
        const float u = kp * error + candidate + dTerm + tune.feedforward;
        const bool saturated = tune.satLimit > 0.0f && std::abs(u) >= tune.satLimit;
        const bool pushingOut = u * error > 0.0f; // output drives further in error's dir
        if (!(saturated && pushingOut)) integral = candidate; // else: just stop, don't reverse
        if (tune.integralCeiling > 0.0f)
            integral = std::clamp(integral, -tune.integralCeiling, tune.integralCeiling);
        else
            integral = std::clamp(integral, -ki, ki);
    }

    return kp * error + integral + dTerm;
}

int quantize(float value, float& carry)
{
    const float total = value + carry;
    if (!std::isfinite(total) ||
        std::abs(total) > static_cast<float>(std::numeric_limits<int>::max() - 1))
    {
        carry = 0.0f;
        return 0;
    }
    const int sent = static_cast<int>(std::round(total));
    carry = total - static_cast<float>(sent);
    return sent;
}

} // namespace

void RecoveredPid::setConfig(const RecoveredPidConfig& config)
{
    RecoveredPidConfig clean = config;
    clean.algorithm = cleanPidAlgorithm(clean.algorithm);
    if (configured_ && clean.algorithm != config_.algorithm) reset();
    auto finiteRange = [](float value, float fallback, float maximum) {
        return std::isfinite(value) ? std::clamp(value, 0.0f, maximum) : fallback;
    };
    clean.kpX = finiteRange(clean.kpX, 0.4f, 50.0f);
    clean.kiX = finiteRange(clean.kiX, 0.02f, 10.0f);
    clean.kdX = finiteRange(clean.kdX, 0.12f, 10.0f);
    clean.kpY = finiteRange(clean.kpY, 0.4f, 50.0f);
    clean.kiY = finiteRange(clean.kiY, 0.02f, 10.0f);
    clean.kdY = finiteRange(clean.kdY, 0.12f, 10.0f);
    clean.deadzoneX = finiteRange(clean.deadzoneX, 5.0f, 200.0f);
    clean.deadzoneY = finiteRange(clean.deadzoneY, 5.0f, 200.0f);
    clean.hardDeadzoneX = finiteRange(clean.hardDeadzoneX, 0.0f, 100.0f);
    clean.hardDeadzoneY = finiteRange(clean.hardDeadzoneY, 0.0f, 100.0f);
    clean.feedforwardX = finiteRange(clean.feedforwardX, 0.0f, 10.0f);
    clean.feedforwardY = finiteRange(clean.feedforwardY, 0.0f, 10.0f);
    auto conversion = [](float value) {
        return std::isfinite(value) && value >= 0.02f && value <= 20.0f ? value : 0.91f;
    };
    clean.motionPixelsPerCountX = conversion(clean.motionPixelsPerCountX);
    clean.motionPixelsPerCountY = conversion(clean.motionPixelsPerCountY);
    clean.motionDelayMs = std::isfinite(clean.motionDelayMs) && clean.motionDelayMs >= 0.0f
        ? std::clamp(clean.motionDelayMs, 0.0f, 200.0f) : -1.0f;
    clean.smoothMaxPixel = finiteRange(clean.smoothMaxPixel, 50.0f, 1000.0f);
    clean.segment = std::isfinite(clean.segment)
        ? std::clamp(clean.segment, 1.0f, 10.0f) : 3.0f;
    clean.followX = finiteRange(clean.followX, 0.0f, 50.0f);
    clean.followY = finiteRange(clean.followY, 0.0f, 50.0f);
    clean.leadHalfBox = finiteRange(clean.leadHalfBox, 0.0f, kMaxLeadHalfBox);
    clean.ballisticStrength = finiteRange(clean.ballisticStrength, 0.0f, 5.0f);
    clean.ballisticMaxTimeMs = finiteRange(clean.ballisticMaxTimeMs, 0.0f, 2000.0f);
    clean.ballisticMaxOffsetPercent = finiteRange(clean.ballisticMaxOffsetPercent, 0.0f, 100.0f);
    enforceBallisticGains(clean);
    // Frozen second-port configuration behavior: only KpX or the segment
    // setting skips one send; changing either Ki clears that axis's integral.
    if (configured_ && (clean.kpX != config_.kpX ||
                        clean.segmentEnabled != config_.segmentEnabled ||
                        clean.segment != config_.segment))
        skipOutputOnce_ = true;
    if (clean.kiX != config_.kiX) integralX_ = 0.0f;
    if (clean.kiY != config_.kiY) integralY_ = 0.0f;
    if (clean.maskX) integralX_ = carryX_ = 0.0f;
    if (clean.maskY) integralY_ = carryY_ = 0.0f;
    config_ = clean;
    configured_ = true;
}

RecoveredPidStep RecoveredPid::update(Vec2 error, Vec2 trackedFeedforward,
                                     double dtSec, bool inHardDeadzoneX, bool inHardDeadzoneY,
                                     const RecoveredPidDynamics* dynamics)
{
    RecoveredPidStep result;
    if (!std::isfinite(error.x) || !std::isfinite(error.y) || !std::isfinite(dtSec))
        return result;

    const float dt = std::clamp(static_cast<float>(dtSec), 0.001f, 0.1f);
    const float ex = static_cast<float>(error.x);
    const float ey = static_cast<float>(error.y);
    const bool observed = config_.algorithm == int(PidAlgorithm::Observed) ||
                          config_.algorithm == int(PidAlgorithm::BallisticObserved);
    const Vec2 measured = observed && dynamics ? dynamics->derivativeError : error;
    if (!std::isfinite(measured.x) || !std::isfinite(measured.y)) return result;
    const float dex = static_cast<float>(measured.x), dey = static_cast<float>(measured.y);
    // A macro axis reset has no historical sample. Seed it from the next
    // observation instead of differentiating against an invented zero.
    if (seedResetX_) { previousX_ = dex; dFilterX_ = 0.0f; seedResetX_ = false; }
    if (seedResetY_) { previousY_ = dey; dFilterY_ = 0.0f; seedResetY_ = false; }
    // Always-on stabilizers, baked to fixed good values (no new knobs):
    //  A  ~20 Hz low-pass on the derivative -> usable kd, higher kp.
    //  B  integral ceiling decoupled from ki (a small fraction of the output
    //     budget) + conditional-integration anti-windup inside axisPid.
    const float ffScaleX = observed ? 240.0f * dt * .91f / config_.motionPixelsPerCountX : 1.0f;
    const float ffScaleY = observed ? 240.0f * dt * .91f / config_.motionPixelsPerCountY : 1.0f;
    const Vec2 anticipatedFF{
        std::isfinite(trackedFeedforward.x) ? config_.feedforwardX * trackedFeedforward.x * ffScaleX : 0.0,
        std::isfinite(trackedFeedforward.y) ? config_.feedforwardY * trackedFeedforward.y * ffScaleY : 0.0};
    const float maxPixel = std::max(0.0f, config_.smoothMaxPixel);
    constexpr float kDerivativeCutoffHz = 20.0f;
    constexpr float kIntegralCeilingFraction = 0.1f;
    const float derivAlpha = dt / (dt + 1.0f / (2.0f * 3.14159265f * kDerivativeCutoffHz));
    auto tuneFor = [&](float deadzone, bool hardHold, float ff) {
        AxisTune tune;
        tune.boundedD = observed && dynamics;
        tune.feedforward = observed ? ff : 0.0f;
        tune.derivAlpha = derivAlpha;
        tune.deadzone = deadzone;
        tune.hardHold = hardHold;
        tune.integralCeiling = kIntegralCeilingFraction * maxPixel;
        tune.satLimit = maxPixel;
        return tune;
    };
    float rawDx = 0.0f, rawDy = 0.0f;
    float px = 0.0f, py = 0.0f;
    if (config_.maskX || inHardDeadzoneX) {
        integralX_ = carryX_ = 0.0f;
        previousX_ = dex;
        dFilterX_ = 0.0f;
        if (inHardDeadzoneX) seedResetX_ = true;
    } else px = axisPid(ex, dex, config_.kpX, config_.kiX, config_.kdX, dt,
                       config_.preserveIntegralOnReverse,
                       tuneFor(config_.deadzoneX, inHardDeadzoneX, anticipatedFF.x),
                       integralX_, previousX_, dFilterX_, rawDx);
    if (config_.maskY || inHardDeadzoneY) {
        integralY_ = carryY_ = 0.0f;
        previousY_ = dey;
        dFilterY_ = 0.0f;
        if (inHardDeadzoneY) seedResetY_ = true;
    } else py = axisPid(ey, dey, config_.kpY, config_.kiY, config_.kdY, dt,
                       config_.preserveIntegralOnReverse,
                       tuneFor(config_.deadzoneY, inHardDeadzoneY, anticipatedFF.y),
                       integralY_, previousY_, dFilterY_, rawDy);
    result.pid = { px, py };
    result.integral = { integralX_, integralY_ };
    result.derivativeRaw = { rawDx, rawDy };

    const float dx = config_.deadzoneX, dy = config_.deadzoneY;
    if (!config_.skipDeadzone)
    {
        // D: true-zero inner band. Inside the innermost fraction the output is
        // exactly zero so the aim settles on the point; it then ramps to full at
        // the deadzone edge. The old 0.1 floor left a persistent nudge that, with
        // integer quantization, showed up as a static tremor around the target.
        constexpr float kInner = 0.2f;
        auto band = [](float radius) {
            return radius <= kInner ? 0.0f : (radius - kInner) / (1.0f - kInner);
        };
        if (dx > 0.0f && dy > 0.0f)
        {
            const float radius = std::hypot(std::abs(ex) / dx, std::abs(ey) / dy);
            if (radius < 1.0f)
            {
                const float scale = band(radius);
                px *= scale;
                py *= scale;
            }
        }
        else if (dx > 0.0f && std::abs(ex) < dx)
            px *= band(std::abs(ex) / dx);
        else if (dy > 0.0f && std::abs(ey) < dy)
            py *= band(std::abs(ey) / dy);
    }
    // Free-wiggle zone (the extra X/Y zone): judged per axis AFTER the existing
    // deadzone above, which is left exactly as it was. Inside it that axis
    // outputs nothing (PID, feedforward and the fractional carry are all cleared).
    // It is deliberately not bypassed by the auto-fire skipDeadzone rule.
    const bool holdX = !config_.maskX && inHardDeadzoneX;
    const bool holdY = !config_.maskY && inHardDeadzoneY;
    if (holdX) px = 0.0f;
    if (holdY) py = 0.0f;
    result.afterDeadzone = { px, py };

    // The tracker already smooths and gates velocity. Do not add another lag
    // after it: a stopped/reversed FF must take effect on this control update.
    const float fx = !config_.maskX && !holdX && std::isfinite(trackedFeedforward.x)
        ? std::max(0.0f, config_.feedforwardX) * static_cast<float>(trackedFeedforward.x) * ffScaleX : 0.0f;
    const float fy = !config_.maskY && !holdY && std::isfinite(trackedFeedforward.y)
        ? std::max(0.0f, config_.feedforwardY) * static_cast<float>(trackedFeedforward.y) * ffScaleY : 0.0f;
    if (holdX) carryX_ = 0.0f;
    if (holdY) carryY_ = 0.0f;
    result.feedforward = {fx, fy};
    const float segment = config_.segmentEnabled && std::isfinite(config_.segment)
        ? std::clamp(config_.segment, 1.0f, 10.0f) : 3.0f;
    const float x = std::clamp(px + fx, -maxPixel, maxPixel) / segment;
    const float y = std::clamp(py + fy, -maxPixel, maxPixel) / segment;
    if (skipOutputOnce_)
    {
        skipOutputOnce_ = false;
        result.carry = { carryX_, carryY_ };
        return result;
    }
    auto saturation = [maxPixel](float value) {
        return value != 0.0f && std::abs(value) >= maxPixel ? (value > 0.0f ? 1.0 : -1.0) : 0.0;
    };
    result.saturation = {saturation(px + fx), saturation(py + fy)};
    result.beforeRounding = { x, y };
    result.counts = { quantize(x, carryX_), quantize(y, carryY_) };
    result.carry = { carryX_, carryY_ };
    return result;
}

void RecoveredPid::resetIntegral()
{
    integralX_ = integralY_ = 0.0f;
}

void RecoveredPid::resetAxes(bool x, bool y)
{
    if (x) { integralX_ = previousX_ = carryX_ = dFilterX_ = 0.0f; seedResetX_ = true; }
    if (y) { integralY_ = previousY_ = carryY_ = dFilterY_ = 0.0f; seedResetY_ = true; }
}

void RecoveredPid::reset()
{
    resetIntegral();
    previousX_ = previousY_ = 0.0f;
    carryX_ = carryY_ = 0.0f;
    dFilterX_ = dFilterY_ = 0.0f;
    configured_ = false;
    skipOutputOnce_ = false;
    seedResetX_ = seedResetY_ = false;
}

} // namespace control
