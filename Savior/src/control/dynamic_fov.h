#pragma once

#include "types.h"
#include <algorithm>
#include <cmath>

namespace control {

class DynamicFov
{
public:
    void configure(Vec2 diameter, bool enabled, int targetDiameter, int shrinkMs, int expandMs)
    {
        base_ = {std::max(0.0, diameter.x) * 0.5, std::max(0.0, diameter.y) * 0.5};
        enabled_ = enabled;
        targetDiameter_ = std::clamp(targetDiameter, 1, 4096);
        shrinkMs_ = std::clamp(shrinkMs, 0, 2000);
        expandMs_ = std::clamp(expandMs, 0, 2000);
        if (!enabled_) reset();
        else updateRadii();
    }

    void reset() { progress_ = 0.0; radii_ = base_; }
    Vec2 radii() const { return radii_; }

    bool contains(const Box& box, Vec2 cross, bool alreadyLocked) const
    {
        if (base_.x <= 0.0 || base_.y <= 0.0) return true;
        // The established lock can still follow within the original FOV.
        const Vec2 r = alreadyLocked ? base_ : radii_;
        const double dx = std::max({box.x - cross.x, 0.0, cross.x - box.x - box.w});
        const double dy = std::max({box.y - cross.y, 0.0, cross.y - box.y - box.h});
        return dx <= r.x && dy <= r.y;
    }

    void follow(const Box&, Vec2, double dt) { animate(true, shrinkMs_, dt); }
    void release(double dt) { animate(false, expandMs_, dt); }

private:
    void animate(bool shrinking, int durationMs, double dt)
    {
        if (!enabled_) { reset(); return; }
        if (!(dt > 0.0) || !std::isfinite(dt)) return;
        const double direction = shrinking ? 1.0 : -1.0;
        // Reverse on the existing curve so brief losses do not stack ease-ins.
        progress_ = durationMs == 0 ? double(shrinking)
            : std::clamp(progress_ + direction * (dt * 1000.0 / durationMs), 0.0, 1.0);
        updateRadii();
    }

    void updateRadii()
    {
        const Vec2 goal{std::min(base_.x, targetDiameter_ * 0.5),
                        std::min(base_.y, targetDiameter_ * 0.5)};
        const double blend = progress_ * progress_ * (3.0 - 2.0 * progress_);
        radii_ = base_ + (goal - base_) * blend;
    }

    Vec2 base_{}, radii_{};
    bool enabled_ = false;
    double progress_ = 0.0;
    int targetDiameter_ = 40;
    int shrinkMs_ = 200;
    int expandMs_ = 120;
};

} // namespace control
