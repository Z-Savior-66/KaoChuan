#pragma once

#include "types.h"
#include <algorithm>
#include <cmath>

namespace control {
// The 2026-10-26 Smith companion: observation age plus device-delay handback.
class ObservedSmithLead {
public:
    Vec2 update(Vec2 velocity, Vec2 pending, double delaySec, double dtSec,
                double observationAgeSec = 0.0) {
        if (!(delaySec >= 0.0) || !std::isfinite(delaySec) || !(dtSec > 0.0) ||
            !std::isfinite(dtSec) || !std::isfinite(velocity.x) || !std::isfinite(velocity.y) ||
            !std::isfinite(pending.x) || !std::isfinite(pending.y)) {
            reset();
            return {};
        }
        const double age = std::isfinite(observationAgeSec) ? std::clamp(observationAgeSec, 0.0, .1) : 0.0;
        const double deviceDelay = std::clamp(delaySec, 0.0, .2);
        pending_ += (pending - pending_) * (-std::expm1(-dtSec / .025));
        const auto axis = [deviceDelay, age](double v, double p, double slow) {
            const double handback = v*p > 0.0 && slow*p > 0.0
                ? std::copysign(std::min({std::abs(p), std::abs(slow), std::abs(v)*deviceDelay}), p) : 0.0;
            return v*age + handback;
        };
        return {axis(velocity.x, pending.x, pending_.x), axis(velocity.y, pending.y, pending_.y)};
    }
    void reset() { pending_ = {}; }
private:
    Vec2 pending_{};
};
}
