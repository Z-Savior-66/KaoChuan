#pragma once

#include "trigger_fsm.h"
#include <algorithm>
#include <cstdint>
#include <limits>
#include <random>

namespace boss {

// 0 = 单发点射 (Tap), 1 = 爆发连射 (Burst), 2 = 区域连射 (ZoneHold).
// 3 (SmartContinuous) is kept as a legacy alias normalized to 2 (ZoneHold).
enum class AmFireMode { SmartClick = 0, Burst = 1, Continuous = 2, SmartContinuous = 3 };

inline int amDelay(int base, int random)
{
    base = std::max(0, base);
    random = std::max(0, random);
    if (random <= 0) return base;
    const int low = std::max(0, base - random);
    const int high = static_cast<int>(std::min<int64_t>(
        static_cast<int64_t>(base) + random, std::numeric_limits<int>::max()));
    thread_local std::mt19937 rng{std::random_device{}()};
    return std::uniform_int_distribution<int>(low, high)(rng);
}

inline AmFireMode amFireMode(int configured, int legacyDuration)
{
    const int raw = configured < 0
        ? (legacyDuration > 0 ? 0 : 2)
        : std::clamp(configured, 0, 3);
    return raw >= 2 ? AmFireMode::Continuous : static_cast<AmFireMode>(raw);
}

// Unified 3-mode trigger FSM:
// - SmartClick (Tap): fires one timed pulse per interval while in zone.
// - Burst: fires `burstCount` timed pulses with intra-burst gap, then cools down.
// - Continuous (ZoneHold): holds left mouse while in zone (+ loss grace), releases on exit.
class AmTriggerFsm {
public:
    using Input = TriggerFsm::Input;
    using Action = TriggerFsm::Action;

    bool configure(AmFireMode mode, int grace, int confirmFrames = 1, int burstCount = 3)
    {
        if (mode == AmFireMode::SmartContinuous) mode = AmFireMode::Continuous;
        const bool release = mode != mode_ && reset();
        mode_ = mode;
        grace_ = std::clamp(grace, 0, 1000);
        confirmFrames_ = std::clamp(confirmFrames, 1, 5);
        burstCount_ = std::clamp(burstCount, 1, 10);
        return release;
    }

    Action tick(const Input& in, bool /*legacyHold*/, int start, int duration,
                int interval, int /*switchCooldown*/, int random,
                int durationRandom, int intervalRandom,
                int preFire = 0, int /*prearmElapsed*/ = 0, int reactionDelay = 0,
                int burstGap = -1, int burstGapRandom = 0)
    {
        Action act;
        if (!in.prerequisite_ready) {
            if (pressed() && accepted_ && !holding()) {
                act.release_left = releaseIfDue(in.now_ms);
            } else if (phase_ != TriggerPhase::Cooldown) {
                act.release_left = reset();
            }
            return act;
        }

        interval_ = std::clamp(interval, 0, 2000);
        random_ = std::clamp(intervalRandom, 0, 500);
        burstGap_ = burstGap >= 0 ? std::clamp(burstGap, 0, 2000) : std::min(interval_, 60);
        burstGapRandom_ = std::clamp(burstGapRandom, 0, 500);

        if (!in.in_zone) {
            confirmHits_ = 0;
            if (!started_ && !pressed()) reactionSince_ = -1;

            if (holding()) {
                if (pressed()) {
                    if (keepHoldingOnTargetLoss(in.now_ms, grace_)) return act;
                    act.release_left = releasePress(in.now_ms);
                    started_ = false;
                    accepted_ = false;
                    lostAt_ = -1;
                    return act;
                }
                if (phase_ == TriggerPhase::Delay) {
                    phase_ = TriggerPhase::Idle;
                    started_ = false;
                    due_ = 0;
                } else if (phase_ == TriggerPhase::Cooldown && in.now_ms >= due_) {
                    phase_ = TriggerPhase::Idle;
                }
                return act;
            }

            // Tap / Burst
            if (pressed()) {
                act.release_left = releaseIfDue(in.now_ms);
                return act;
            }
            if (started_) {
                if (grace_ > 0 && in.now_ms - clickLostAt(in.now_ms) < grace_) {
                    return act;
                }
                act.release_left = endTarget(in.now_ms);
                return act;
            }
            if (phase_ == TriggerPhase::Cooldown && in.now_ms >= due_) {
                phase_ = TriggerPhase::Idle;
            }
            return act;
        }

        // Crosshair is inside hit zone
        lostAt_ = -1;
        clickLostAtMs_ = -1;

        if (!started_ && !pressed() && phase_ != TriggerPhase::Delay) {
            if (confirmFrames_ > 1) {
                if (in.fresh_frame) ++confirmHits_;
                if (confirmHits_ < confirmFrames_) return act;
            }
            reactionDelay = std::clamp(reactionDelay, 0, 2000);
            if (reactionDelay > 0) {
                if (reactionSince_ < 0 || reactionSetting_ != reactionDelay) {
                    reactionSince_ = in.now_ms;
                    reactionSetting_ = reactionDelay;
                }
                if (in.now_ms - reactionSince_ < reactionDelay) return act;
            }
            reactionSince_ = -1;
        }

        if (in.now_ms < due_) return act;

        if (phase_ == TriggerPhase::Pressed) {
            if (holding()) return act;
            act.release_left = releasePress(in.now_ms);
            return act;
        }

        if (phase_ == TriggerPhase::Cooldown) phase_ = TriggerPhase::Idle;

        if (phase_ != TriggerPhase::Delay) {
            const bool firstShot = !started_;
            started_ = true;
            const int delay = firstShot ? amDelay(start, random) : 0;
            if (preFire > 0) act.prepare_fire = true;
            due_ = in.now_ms + std::max(delay, preFire);
            if (due_ > in.now_ms) {
                phase_ = TriggerPhase::Delay;
                return act;
            }
        }

        phase_ = TriggerPhase::Pressed;
        act.press_left = act.fired = true;
        if (holding()) {
            holdMs_ = 0;
            due_ = 0;
        } else {
            if (mode_ == AmFireMode::Burst) {
                if (burstRemaining_ <= 0) burstRemaining_ = burstCount_;
                --burstRemaining_;
            }
            holdMs_ = std::max(1, amDelay(duration, durationRandom));
            due_ = in.now_ms + holdMs_;
        }
        return act;
    }

    void confirmPress(int64_t sentAt)
    {
        accepted_ = true;
        if (!holding()) due_ = sentAt + holdMs_;
    }

    void rejectPress(int64_t now)
    {
        if (mode_ == AmFireMode::Burst && burstRemaining_ < burstCount_) {
            ++burstRemaining_;
        }
        if (accepted_ && !holding()) releasePress(now);
        else reset();
    }

    bool endTarget(int64_t now)
    {
        if (holding()) {
            const bool released = pressed() ? releasePress(now) : false;
            const bool cooling = phase_ == TriggerPhase::Cooldown;
            const int64_t nextPress = due_;
            const int gap = cooldownMs_;
            reset();
            if (cooling) {
                phase_ = TriggerPhase::Cooldown;
                due_ = nextPress;
                cooldownMs_ = gap;
            }
            return released;
        }
        const bool release = releasePress(now);
        const bool cooling = phase_ == TriggerPhase::Cooldown;
        const int64_t nextPress = due_;
        const int gap = cooldownMs_;
        reset();
        if (cooling) {
            phase_ = TriggerPhase::Cooldown;
            due_ = nextPress;
            cooldownMs_ = gap;
        }
        return release;
    }

    bool keepHoldingOnTargetLoss(int64_t now, int grace)
    {
        if (!pressed() || !holding()) return false;
        const int g = std::clamp(grace, 0, 1000);
        if (g <= 0) return false;
        if (lostAt_ < 0) lostAt_ = now;
        return now - lostAt_ < g;
    }

    bool keepCycleOnTargetLoss(int64_t now, int grace)
    {
        if (holding() || !started_) return false;
        const int g = std::clamp(grace, 0, 1000);
        if (g <= 0) return false;
        return now - clickLostAt(now) < g;
    }

    bool releasePress(int64_t now = 0)
    {
        if (mode_ == AmFireMode::Burst && burstRemaining_ > 0) {
            return releasePress(now, burstGap_, burstGapRandom_);
        }
        const bool released = releasePress(now, interval_, random_);
        if (released && mode_ == AmFireMode::Burst && burstRemaining_ <= 0) {
            started_ = false;
        }
        return released;
    }

    bool releasePress(int64_t now, int interval, int random)
    {
        if (!pressed()) return false;
        phase_ = TriggerPhase::Cooldown;
        cooldownMs_ = amDelay(std::clamp(interval, 0, 2000), std::clamp(random, 0, 500));
        due_ = now + std::max(1, cooldownMs_);
        return true;
    }

    // Release a timed press even if no detection has arrived.
    bool releaseIfDue(int64_t now)
    {
        return pressed() && !holding() && now >= due_ && releasePress(now);
    }

    void restartCooldown(int64_t releasedAt)
    {
        if (phase_ == TriggerPhase::Cooldown)
            due_ = releasedAt + std::max(1, cooldownMs_);
    }

    bool holdZoneOnBriefMiss(bool hit, int /*track*/, int64_t now, int grace)
    {
        if (hit) { lostAt_ = -1; clickLostAtMs_ = -1; return true; }
        if (!holding()) return keepCycleOnTargetLoss(now, grace);
        return keepHoldingOnTargetLoss(now, grace);
    }

    bool reset()
    {
        const bool release = pressed();
        phase_ = TriggerPhase::Idle;
        started_ = false;
        accepted_ = false;
        due_ = 0;
        lostAt_ = -1;
        clickLostAtMs_ = -1;
        reactionSince_ = -1;
        reactionSetting_ = 0;
        confirmHits_ = 0;
        burstRemaining_ = 0;
        interval_ = random_ = cooldownMs_ = 0;
        burstGap_ = burstGapRandom_ = 0;
        return release;
    }

    TriggerPhase phase() const { return reactionSince_ >= 0 ? TriggerPhase::Delay : phase_; }
    bool pressed() const { return phase_ == TriggerPhase::Pressed; }
    bool holding() const { return mode_ == AmFireMode::Continuous || mode_ == AmFireMode::SmartContinuous; }
    bool holdingActive() const { return holding() && pressed(); }
    bool continuousActive() const { return false; }
    bool smartContinuousActive(bool /*targetPresent*/) const { return false; }
    bool started() const { return started_; }
    bool acceptedClick() const { return !holding() && accepted_; }
    AmFireMode mode() const { return mode_; }

private:
    int64_t clickLostAt(int64_t now)
    {
        if (clickLostAtMs_ < 0) clickLostAtMs_ = now;
        return clickLostAtMs_;
    }

    AmFireMode mode_ = AmFireMode::Continuous;
    TriggerPhase phase_ = TriggerPhase::Idle;
    bool started_ = false;
    bool accepted_ = false;
    int holdMs_ = 0;
    int grace_ = 20;
    int confirmFrames_ = 1;
    int confirmHits_ = 0;
    int burstCount_ = 3;
    int burstRemaining_ = 0;
    int interval_ = 0;
    int random_ = 0;
    int burstGap_ = 0;
    int burstGapRandom_ = 0;
    int cooldownMs_ = 0;
    int64_t due_ = 0;
    int64_t lostAt_ = -1;
    int64_t clickLostAtMs_ = -1;
    int64_t reactionSince_ = -1;
    int reactionSetting_ = 0;
};

} // namespace boss
