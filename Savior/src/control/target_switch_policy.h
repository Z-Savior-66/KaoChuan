#pragma once
#include "world_types.h"
#include <limits>

namespace control {
struct SwitchCandidate { int id = -1; double score = 0, rangeRatio = 1; };
class TargetSwitchPolicy {
public:
    int select(const std::vector<SwitchCandidate>& candidates, const WorldSettings& cfg,
               int64_t nowUs, int64_t observationUs, int forcedId = -1) {
        if (lastNow_ && nowUs < lastNow_) reset();
        lastNow_ = nowUs;
        const bool newImage = observationUs > lastObservation_;
        if (newImage) lastObservation_ = observationUs;
        const SwitchCandidate* current = nullptr;
        const SwitchCandidate* best = nullptr;
        for (const auto& c : candidates) {
            if (c.id == locked_) current = &c;
            if (!best || c.score > best->score || (c.score == best->score && c.id < best->id)) best = &c;
            if (c.id == forcedId) { acquire(c, nowUs); reason_ = "手动指定目标"; return c.id; }
        }
        if (current && newImage) { lastSeen_ = nowUs; ratio_ = current->rangeRatio; }
        const double strength = std::clamp((ratio_ - 0.4) / 0.3, 0.0, 1.0);
        const int grace = int(std::lerp(std::min(cfg.lostGraceMs, 120), cfg.lostGraceMs, strength));
        graceRemaining_ = locked_ >= 0 && !current
            ? std::max(0, grace - int((nowUs-lastSeen_)/1000)) : 0;
        if (locked_ >= 0 && !current && graceRemaining_ > 0) {
            clearChallenge(); reason_ = "短暂丢失，保留身份并暂停输出"; return -1;
        }
        if (locked_ >= 0 && !current) { locked_ = -1; clearChallenge(); }
        if (!best) { reason_ = "等待目标"; return -1; }
        if (locked_ < 0) { acquire(*best, nowUs); reason_ = "获取目标"; return best->id; }
        if (current && best->id == current->id) {
            clearChallenge(); reason_ = "保持当前目标"; return current->id;
        }
        const int cooldown = int(std::lerp(std::min(cfg.cooldownMs, 150), cfg.cooldownMs, strength));
        const double margin = std::lerp(std::min(cfg.scoreMargin, .10), cfg.scoreMargin, strength);
        if (nowUs-acquired_ < int64_t(cooldown)*1000 || !current || best->score < current->score+margin) {
            clearChallenge(); reason_ = "保护当前锁定"; return locked_;
        }
        if (newImage) {
            if (challenger_ != best->id) {
                challenger_ = best->id; challengeStart_ = nowUs; confirmations_ = 1;
            } else ++confirmations_;
        }
        const int confirm = int(std::lerp(std::min(cfg.confirmMs, 100), cfg.confirmMs, strength));
        confirmRemaining_ = std::max(0, confirm-int((nowUs-challengeStart_)/1000));
        if (newImage && challenger_ == best->id && confirmations_ >= 2 && confirmRemaining_ == 0) {
            acquire(*best, nowUs); reason_ = "挑战者持续胜出，允许转火"; return best->id;
        }
        reason_ = "确认挑战者，继续保持当前目标";
        return locked_;
    }
    void reset() { *this = TargetSwitchPolicy{}; }
    void pauseChallenge() { clearChallenge(); reason_ = "等待有效准星"; }
    int lockedId() const { return locked_; }
    void telemetry(WorldView& view) const {
        view.lockedId = locked_; view.challengerId = challenger_;
        view.confirmRemainingMs = confirmRemaining_; view.graceRemainingMs = graceRemaining_;
        view.reason = reason_;
    }
private:
    void clearChallenge() { challenger_ = -1; challengeStart_ = 0; confirmations_ = confirmRemaining_ = 0; }
    void acquire(const SwitchCandidate& c, int64_t now) {
        locked_ = c.id; ratio_ = c.rangeRatio; acquired_ = lastSeen_ = now;
        graceRemaining_ = 0; clearChallenge();
    }
    int locked_ = -1, challenger_ = -1, confirmations_ = 0;
    int graceRemaining_ = 0, confirmRemaining_ = 0;
    int64_t acquired_ = 0, lastSeen_ = 0, challengeStart_ = 0, lastNow_ = 0, lastObservation_ = 0;
    double ratio_ = 1;
    std::string reason_;
};
}
