#pragma once
#include <algorithm>
#include <chrono>

namespace capture {
// Delivery health, separate from a driver's "running" flag. Do not apply this
// to desktop capture: a quiet desktop may legitimately produce no new frames.
class FrameRecovery {
public:
    using Clock = std::chrono::steady_clock;
    explicit FrameRecovery(Clock::time_point opened) { reset(opened); }
    void reset(Clock::time_point opened) { lastFrame_ = opened; delivered_ = false; }
    void received(Clock::time_point now) { lastFrame_ = now; delivered_ = true; }
    bool shouldReopen(Clock::time_point now, int fps) const {
        const auto frameAllowance = std::chrono::milliseconds(fps > 0 ? (4000LL + fps - 1) / fps : 0);
        const auto deadline = std::max(frameAllowance,
            std::chrono::milliseconds(delivered_ ? 2000 : 5000));
        return now - lastFrame_ >= deadline;
    }
    bool hasDelivered() const { return delivered_; }
private:
    Clock::time_point lastFrame_;
    bool delivered_ = false;
};
}
