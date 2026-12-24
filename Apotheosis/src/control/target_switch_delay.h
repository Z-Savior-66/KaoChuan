#pragma once
#include <algorithm>
#include <cstdint>
namespace control {
class TargetSwitchDelay {
    int accepted_ = -1, pending_ = -1;
    int64_t since_ = 0, last_ = 0, acceptedSeenUs_ = 0;
public:
    bool ready(int id, int64_t imageUs, int delayMs, bool acceptedPresent = false) {
        if (id < 0) return false;
        const int clampedMs = std::clamp(delayMs, 0, 5000);
        const int64_t delayUs = int64_t(clampedMs) * 1000;
        if (imageUs < last_) {
            reset();
        }
        last_ = imageUs;
        if (clampedMs <= 0) {
            accepted_ = id;
            acceptedSeenUs_ = imageUs;
            pending_ = -1;
            return true;
        }
        if (accepted_ < 0 || id == accepted_) {
            accepted_ = id;
            acceptedSeenUs_ = imageUs;
            pending_ = -1;
            return true;
        }
        // When the previously accepted target is no longer present, count the
        // switch cooldown from when it was last seen. If the screen has been
        // empty for >= delayMs, acquire the new target immediately.
        if (!acceptedPresent && acceptedSeenUs_ > 0) {
            if (imageUs - acceptedSeenUs_ >= delayUs) {
                accepted_ = id;
                acceptedSeenUs_ = imageUs;
                pending_ = -1;
                return true;
            }
            pending_ = id;
            since_ = acceptedSeenUs_;
            return false;
        }
        if (last_ > 0 && imageUs - last_ > 200000) {
            pending_ = -1;
            since_ = imageUs;
        }
        if (pending_ != id) {
            pending_ = id;
            since_ = imageUs;
        }
        if (imageUs - since_ < delayUs) return false;
        accepted_ = id;
        acceptedSeenUs_ = imageUs;
        pending_ = -1;
        return true;
    }
    void touchAccepted(int64_t imageUs) {
        if (accepted_ >= 0 && imageUs >= acceptedSeenUs_) acceptedSeenUs_ = imageUs;
    }
    void miss() { pending_ = -1; }
    void miss(int64_t imageUs) {
        // Tolerate one or two missed observations of the challenger. A
        // sustained observation gap requires a new confirmation period.
        if (imageUs < last_ || imageUs - last_ > 60000) miss();
    }
    int pendingId() const { return pending_; }
    void reset() { *this = TargetSwitchDelay{}; }
};
}
