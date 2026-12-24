#pragma once

#include <algorithm>
#include <cstdint>

namespace mouse_async {
// A keyboard sequence belongs to a shot whose left-down was sent. A failed
// left-up report must not cancel the post-shot sequence.
struct Switch31ShotGate {
    bool armed = false;
    int delayMs = 0;
    int minHoldMs = 20;
    int64_t pressedAtMs = 0;

    void onPress(bool sent, bool enabled, int delay, int hold, int64_t now) {
        armed = sent && enabled;
        delayMs = std::clamp(delay, 0, 2000);
        minHoldMs = std::max(20, hold);
        pressedAtMs = now;
    }

    int onRelease(int64_t now) {
        // Successful left-down owns one sequence, even when loss forces an early up.
        const bool complete = armed;
        (void)now;
        const int delay = complete ? delayMs : -1;
        *this = {};
        return delay;
    }

    int remainingHoldMs(int64_t now) const {
        if (!armed) return 0;
        return static_cast<int>(std::clamp<int64_t>(
            pressedAtMs + minHoldMs - now, 0, minHoldMs));
    }

    void cancel() { *this = {}; }
};

// A completed keyboard sequence does not authorize another shot. First reset
// the shot prerequisites, then acquire an image captured after the last tap
// and equip settling time. Inference queued during switching cannot re-arm it.
class Switch31CycleGate {
public:
    void onSubmitted() { awaiting_ = true; captureAfterNs_ = 0; }

    bool finishIfReady(bool busy, int64_t finishedNs) {
        if (!awaiting_ || busy || finishedNs <= 0) return false;
        awaiting_ = false;
        captureAfterNs_ = finishedNs;
        return true;
    }

    bool acceptsFrame(bool fresh, int64_t captureNs) {
        if (awaiting_) return false;
        if (captureAfterNs_ <= 0) return true;
        if (!fresh || captureNs <= captureAfterNs_) return false;
        captureAfterNs_ = 0;
        return true;
    }

private:
    bool awaiting_ = false;
    int64_t captureAfterNs_ = 0;
};
}
