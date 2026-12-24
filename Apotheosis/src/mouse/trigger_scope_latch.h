#pragma once

#include "mouse/trigger_target.h"
#include <algorithm>
#include <cstdint>

namespace boss {

// Latches target snapshot and firing qualification across auto-scope zoom/animation.
// - Armed when auto-scope starts on a valid in-zone target.
// - Once scope becomes ready, qualifies the shot without re-checking the hit zone every frame.
// - Survives 1-2 frame detection drops; cancels ONLY when >= 2 consecutive fresh frames miss
//   AND elapsed miss duration reaches `disappearConfirmMs`, or on explicit reset/disable/cancel.
class ScopeShotLatch {
public:
    struct Snapshot {
        bool active = false;
        bool qualified = false;
        int trackId = -1;
        int classId = -1;
        control::Box box{};
        control::Vec2 point{};
        int64_t triggeredAtMs = 0;
        int consecutiveFreshMisses = 0;
        int64_t firstMissAtMs = -1;
    };

    void arm(const TriggerTarget& target, int64_t nowMs) {
        if (!target.valid) return;
        const bool wasQualified = snapshot_.active && snapshot_.qualified;
        snapshot_.active = true;
        snapshot_.qualified = wasQualified;
        snapshot_.trackId = target.trackId;
        snapshot_.classId = target.classId;
        snapshot_.box = target.box;
        snapshot_.point = target.point;
        if (snapshot_.triggeredAtMs <= 0) snapshot_.triggeredAtMs = nowMs;
        snapshot_.consecutiveFreshMisses = 0;
        snapshot_.firstMissAtMs = -1;
    }

    // Returns true if latch remains active; returns false if cancelled due to true disappearance.
    bool observe(bool freshFrame, const TriggerTarget& currentTarget,
                 bool scopeReady, int64_t nowMs, int disappearConfirmMs) {
        if (!snapshot_.active) return false;

        if (currentTarget.valid) {
            snapshot_.trackId = currentTarget.trackId;
            snapshot_.classId = currentTarget.classId;
            snapshot_.box = currentTarget.box;
            snapshot_.point = currentTarget.point;
            snapshot_.consecutiveFreshMisses = 0;
            snapshot_.firstMissAtMs = -1;
        } else if (freshFrame) {
            ++snapshot_.consecutiveFreshMisses;
            if (snapshot_.firstMissAtMs < 0)
                snapshot_.firstMissAtMs = nowMs;
        }

        const int confirmMs = std::max(0, disappearConfirmMs);
        if (snapshot_.consecutiveFreshMisses >= 2 &&
            snapshot_.firstMissAtMs >= 0 &&
            (nowMs - snapshot_.firstMissAtMs) >= confirmMs) {
            reset();
            return false;
        }

        if (scopeReady) snapshot_.qualified = true;
        return true;
    }

    void reset() { snapshot_ = {}; }

    bool active() const { return snapshot_.active; }
    bool qualified() const { return snapshot_.active && snapshot_.qualified; }
    const Snapshot& snapshot() const { return snapshot_; }

private:
    Snapshot snapshot_{};
};

} // namespace boss
