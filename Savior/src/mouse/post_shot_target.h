#pragma once
#include "control/types.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

namespace boss {
// Follow the box actually fired at. An unrelated detection must not keep a
// completed target's firing cycle alive. Only new capture timestamps age loss.
// Ordinary continuous fire opts out: only deactivation ends that press.
class PostShotTargetGuard {
public:
    enum class State { Inactive, Present, Waiting, Lost };
    void arm(int classId, control::Box box, int64_t captureNs) {
        if (!box.valid()) return;
        active_ = true; classId_ = classId; box_ = box;
        lastCaptureNs_ = captureNs; missingAtNs_ = -1; missingFrames_ = 0;
    }
    State observe(const std::vector<control::Candidate>& candidates,
                  bool fresh, int64_t captureNs, int graceMs,
                  control::Vec2 selfMotionPx, double confidence,
                  bool stopOnTargetLoss = true, int requiredMisses = 1) {
        if (!stopOnTargetLoss) {
            reset();
            return State::Inactive;
        }
        if (!active_) return State::Inactive;
        if (!fresh || captureNs <= lastCaptureNs_)
            return missingAtNs_ >= 0 ? State::Waiting : State::Present;
        lastCaptureNs_ = captureNs;
        box_.x -= selfMotionPx.x; box_.y -= selfMotionPx.y;
        const control::Candidate* best = nullptr;
        double distance = std::numeric_limits<double>::infinity();
        for (const auto& c : candidates) {
            if (c.classId != classId_ || !c.box.valid() || c.confidence < confidence) continue;
            const double d = (c.box.center() - box_.center()).norm();
            const double ratio = c.box.area() / std::max(1., box_.area());
            if (ratio < .2 || ratio > 5. || d > std::max(12., box_.diagonal() * .8)) continue;
            if (d < distance) { distance = d; best = &c; }
        }
        if (best) {
            box_ = best->box; missingAtNs_ = -1; missingFrames_ = 0;
            return State::Present;
        }
        if (missingAtNs_ < 0) missingAtNs_ = captureNs;
        if (missingFrames_ < requiredMisses) ++missingFrames_;
        return missingFrames_ >= requiredMisses &&
            captureNs - missingAtNs_ >= int64_t(std::clamp(graceMs, 0, 1000)) * 1000000
            ? State::Lost : State::Waiting;
    }
    void reset() { *this = {}; }
    bool active() const { return active_; }
    int classId() const { return classId_; }
private:
    bool active_ = false;
    int classId_ = -1;
    int missingFrames_ = 0;
    control::Box box_{};
    int64_t lastCaptureNs_ = 0, missingAtNs_ = -1;
};
}
