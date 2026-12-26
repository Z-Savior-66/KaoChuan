#pragma once
#include "config/config.h"
#include <span>
#include <sstream>

namespace runtime::ballistics {
inline constexpr size_t maxSteps = 4096;
inline constexpr int maxDurationMs = 180000;

inline bool validStep(const BallisticStep& s) {
    return s.waitMs >= 0 && s.waitMs <= 60000 && s.dx >= -2048 && s.dx <= 2048 && s.dy >= -2048 && s.dy <= 2048;
}

inline bool valid(const std::vector<BallisticStep>& steps) {
    if (steps.empty() || steps.size() > maxSteps) return false;
    int elapsed = 0;
    bool moves = false;
    for (const auto& s : steps) {
        if (!validStep(s) || (elapsed += s.waitMs) > maxDurationMs) return false;
        moves |= s.dx != 0 || s.dy != 0;
    }
    return moves;
}

inline std::vector<BallisticStep> readSteps(const std::string& text) {
    std::istringstream in(text);
    std::vector<BallisticStep> result;
    while (in >> std::ws && !in.eof()) {
        BallisticStep s;
        if (!(in >> s.waitMs >> s.dx >> s.dy) || !validStep(s) || result.size() >= maxSteps) return {};
        result.push_back(s);
    }
    return valid(result) ? result : std::vector<BallisticStep>{};
}

class Playback {
public:
    void reset() { started_ = -1; }
    control::Counts advance(int64_t now, std::span<const BallisticStep> steps) {
        if (started_ < 0 || now < last_) {
            started_ = now;
            cursor_ = 0;
            deadline_ = 0;
            completedX_ = 0;
            completedY_ = 0;
            emittedX_ = 0;
            emittedY_ = 0;
        }
        last_ = now;
        const auto elapsed = now - started_;
        while (cursor_ < steps.size() && deadline_ + steps[cursor_].waitMs <= elapsed) {
            const auto& step = steps[cursor_++];
            deadline_ += step.waitMs;
            completedX_ += step.dx;
            completedY_ += step.dy;
        }
        double targetX = double(completedX_);
        double targetY = double(completedY_);
        // Continuously interpolate within the active step so larger intervals
        // (e.g. 20ms or 50ms) distribute smoothly 1 count at a time with zero drift.
        if (cursor_ < steps.size() && steps[cursor_].waitMs > 0) {
            const auto& cur = steps[cursor_];
            const double frac = std::clamp(double(elapsed - deadline_) / double(cur.waitMs), 0.0, 1.0);
            targetX += double(cur.dx) * frac;
            targetY += double(cur.dy) * frac;
        }
        const int wantX = int(std::round(targetX));
        const int wantY = int(std::round(targetY));
        control::Counts result{wantX - emittedX_, wantY - emittedY_};
        emittedX_ = wantX;
        emittedY_ = wantY;
        return result;
    }
private:
    int64_t started_ = -1, last_ = 0, deadline_ = 0;
    size_t cursor_ = 0;
    int completedX_ = 0, completedY_ = 0;
    int emittedX_ = 0, emittedY_ = 0;
};
}
