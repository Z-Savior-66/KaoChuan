#pragma once

#include "types.h"

#include <algorithm>
#include <cmath>

namespace control {

// The tracker's prediction reacts sooner than its legacy FF velocity, but a
// single noisy observation must not become a full FF/Smith/manual-lead jump.
// All three consumers share this response. Deceleration may reduce its output
// immediately; acceleration retains a short filter to reject feedback noise.
class VelocityResponse {
public:
    Vec2 update(Vec2 velocity, double dt) {
        if (!(dt > 0) || !std::isfinite(dt) ||
            !std::isfinite(velocity.x) || !std::isfinite(velocity.y)) {
            reset();
            return {};
        }
        history_[index_] = velocity;
        index_ = (index_ + 1) % 3;
        count_ = std::min(count_ + 1, 3);
        const auto median = [](double a, double b, double c) {
            return std::max(std::min(a,b),std::min(std::max(a,b),c));
        };
        const Vec2 robust = count_ == 3 ? Vec2{
            median(history_[0].x,history_[1].x,history_[2].x),
            median(history_[0].y,history_[1].y,history_[2].y)} : velocity;
        constexpr double kVelocityTauSec = .012;
        const double alpha = -std::expm1(-dt / kVelocityTauSec);
        velocity_ += (robust - velocity_) * alpha;
        const auto current = [](double filtered, double observed) {
            if (filtered * observed <= 0) return 0.0;
            return std::copysign(std::min(std::abs(filtered),std::abs(observed)),observed);
        };
        return {current(velocity_.x,robust.x), current(velocity_.y,robust.y)};
    }
    void reset() {
        index_ = count_ = 0;
        velocity_ = {};
        for (auto& value : history_) value = {};
    }
private:
    Vec2 history_[3]{}, velocity_{};
    int index_ = 0, count_ = 0;
};

} // namespace control
