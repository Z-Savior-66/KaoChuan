#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace control {

enum class OpticKind {Unknown,Classic1,Holo1,Variable12,Bruiser2,Variable24,Ranger3,Sniper6,Variable48,AmbiguousSniper};

struct OpticSelection {
    OpticKind kind = OpticKind::Unknown;
    int scope = 0;
    bool confirmed = false;
    bool high = false;
    int64_t observedUs = 0;
    bool readoutSynced = false;
};

struct OpticZoomHint {
    int magnification = 0;
    int x = 0, y = 0, width = 0, height = 0;
};

class OpticScopeState {
public:
    static bool supported(OpticKind kind) {
        return kind >= OpticKind::Classic1 && kind <= OpticKind::Ranger3;
    }

    void setAds(bool ads, int64_t nowUs) {
        if (ads_ == ads) return;
        ads_ = ads;
        adsSinceUs_ = ads ? nowUs : 0;
        clearPending();
        clearHint();
    }

    void observe(OpticKind kind, int64_t imageUs) {
        if (!ads_ || imageUs <= lastUs_ || imageUs < adsSinceUs_) return;
        if (imageUs - lastUs_ > 240000) {
            clearPending();
            clearHint();
        }
        lastUs_ = imageUs;
        if (kind == OpticKind::Unknown) {
            clearPending();
            clearHint();
            return;
        }
        if (kind == current_) {
            confirmedUs_ = imageUs;
            clearPending();
            return;
        }
        clearHint();
        if (kind != pending_) {
            pending_ = kind;
            pendingSince_ = imageUs;
            pendingCount_ = 1;
        } else {
            ++pendingCount_;
        }
        if (pendingCount_ < 3 || imageUs - pendingSince_ < 40000) return;

        current_ = kind;
        confirmedUs_ = imageUs;
        high_ = false;
        readoutSynced_ = false;
        clearPending();
    }

    // Only new and steady full readouts can correct the remembered position.
    void observeHint(OpticZoomHint hint, int64_t imageUs) {
        if (!readingZoom() || pending_ != OpticKind::Unknown ||
            imageUs < adsSinceUs_ + 120000 || imageUs < nextHintUs_) return;
        if (imageUs <= hintUs_) return;
        const int low = current_ == OpticKind::Variable12 ? 1 : 2;
        const int high = low * 2;
        if (hint.magnification != low && hint.magnification != high) {
            clearHint();
            return;
        }
        const int tolerance = std::max(3, hint.height / 5);
        const bool steady = hint.magnification == priorHint_.magnification &&
            imageUs - hintUs_ <= 220000 &&
            std::abs(hint.x - priorHint_.x) <= tolerance &&
            std::abs(hint.y - priorHint_.y) <= tolerance &&
            std::abs(hint.width - priorHint_.width) <= tolerance &&
            std::abs(hint.height - priorHint_.height) <= tolerance;
        if (!steady) {
            hintCount_ = 0;
            hintSinceUs_ = imageUs;
        }
        ++hintCount_;
        priorHint_ = hint;
        hintUs_ = imageUs;
        if (hintCount_ >= 3 && imageUs - hintSinceUs_ >= 80000) {
            high_ = hint.magnification == high;
            readoutSynced_ = true;
        }
    }

    void keys(bool zoomDown, bool resetDown, bool zoomEnabled, int64_t nowUs) {
        const bool zoomEdge = zoomDown && !keyHeld_;
        const bool resetEdge = resetDown && !resetHeld_;
        keyHeld_ = zoomDown;
        resetHeld_ = resetDown;
        if (resetEdge && current_ == OpticKind::Variable24) {
            high_ = false;
        } else if (zoomEdge && zoomEnabled && ads_ &&
                   (current_ == OpticKind::Variable12 || current_ == OpticKind::Variable24)) {
            high_ = !high_;
        } else {
            return;
        }
        nextHintUs_ = nowUs + 180000;
        readoutSynced_ = false;
        clearHint();
    }

    OpticSelection selection() const {
        OpticSelection out;
        out.kind = current_;
        out.observedUs = confirmedUs_;
        out.confirmed = supported(current_);
        out.high = high_;
        out.readoutSynced = readoutSynced_;
        switch (current_) {
        case OpticKind::Variable12: out.scope = high_ ? 1 : 0; break;
        case OpticKind::Bruiser2: out.scope = 1; break;
        case OpticKind::Variable24: out.scope = high_ ? 3 : 1; break;
        case OpticKind::Ranger3: out.scope = 2; break;
        default: break;
        }
        return out;
    }

    bool readingZoom() const {
        return ads_ && (current_ == OpticKind::Variable12 || current_ == OpticKind::Variable24);
    }
    void reset() { *this = OpticScopeState{}; }

private:
    void clearPending() {
        pending_ = OpticKind::Unknown;
        pendingCount_ = 0;
    }

    void clearHint() {
        hintCount_ = 0;
        priorHint_ = {};
    }

    OpticKind current_ = OpticKind::Unknown;
    OpticKind pending_ = OpticKind::Unknown;
    int pendingCount_ = 0;
    int64_t pendingSince_ = 0, lastUs_ = 0, confirmedUs_ = 0;
    bool ads_ = false, high_ = false, keyHeld_ = false, resetHeld_ = false;
    bool readoutSynced_ = false;
    int64_t adsSinceUs_ = 0, nextHintUs_ = 0, hintUs_ = 0, hintSinceUs_ = 0;
    int hintCount_ = 0;
    OpticZoomHint priorHint_;
};

} // namespace control

