#pragma once

namespace boss {

// Keep an unconfirmed left-up independent of the trigger's phase/reset.
// The caller serializes access alongside the trigger and output ownership.
class TriggerLeftOutput {
public:
    template<class Mouse>
    bool press(Mouse& mouse) {
        if (pending_) return false;
        // A failed write/ack may still have reached the device. Reconcile up
        // before attempting another down, including on the same hotkey hold.
        pending_ = true;
        if (mouse.pressLeftButton()) {
            pending_ = false;
            return true;
        }
        return false;
    }

    template<class Mouse>
    bool release(Mouse& mouse) {
        pending_ = true;
        return retry(mouse);
    }

    template<class Mouse>
    bool retry(Mouse& mouse) {
        if (pending_ && mouse.releaseLeftButton()) pending_ = false;
        return !pending_;
    }

    bool pending() const { return pending_; }
    void deferRelease() { pending_ = true; }

private:
    bool pending_ = false;
};

} // namespace boss
