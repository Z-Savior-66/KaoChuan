#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <span>
#include <array>
#include <string>
#include <vector>
#include "control/types.h"
#include "macro/macro_config.h"

namespace runtime {

inline control::Vec2 recoilAlongLine(double distance, double angleDegrees)
{
    if (!std::isfinite(angleDegrees)) angleDegrees = 0;
    const double radians = angleDegrees * std::numbers::pi / 180.0;
    return {distance * std::sin(radians), distance * std::cos(radians)};
}

inline control::Vec2 recoilAlongPath(double distance, double maximum, double angleDegrees,
                                    std::span<const control::Vec2> points, bool uniformTime = false)
{
    if (points.size() < 2) return recoilAlongLine(distance, angleDegrees);
    if (distance <= 0 || maximum <= 0) return {};
    double length = 0;
    for (size_t i = 1; i < points.size(); ++i)
        length += (points[i] - points[i - 1]).norm();
    if (length <= 0) return recoilAlongLine(distance, angleDegrees);
    if (uniformTime) {
        const double position = std::clamp(distance / maximum, 0.0, 1.0) * (points.size() - 1);
        const auto i = std::min(size_t(position), points.size() - 2);
        const auto point = points[i] + (points[i+1] - points[i]) * (position - i);
        return (point - points.front()) * (maximum / length);
    }

    double remaining = std::min(distance / maximum, 1.0) * length;
    for (size_t i = 1; i < points.size(); ++i) {
        const auto segment = points[i] - points[i - 1];
        const double segmentLength = segment.norm();
        if (segmentLength <= 0) continue;
        if (remaining <= segmentLength)
            return (points[i - 1] - points.front() + segment * (remaining / segmentLength)) * (maximum / length);
        remaining -= segmentLength;
    }
    return (points.back() - points.front()) * (maximum / length);
}

inline const std::array<std::string, 5> recoilTriggerKeys{
    "LeftMouseButton", "RightMouseButton", "MiddleMouseButton", "X1MouseButton", "X2MouseButton"};

inline std::vector<std::string> recoilInputKeys(const std::string& binding)
{
    std::vector<std::string> keys;
    for (size_t start = 0; ; ) {
        const auto separator = binding.find('+', start);
        const auto key = binding.substr(start, separator == std::string::npos ? separator : separator - start);
        if (keys.size() >= 16 || std::find(keys.begin(),keys.end(),key)!=keys.end()) return {};
        if (std::find(recoilTriggerKeys.begin(), recoilTriggerKeys.end(), key) == recoilTriggerKeys.end() &&
            std::none_of(macros::keys().begin(), macros::keys().end(), [&](const auto& entry) { return entry.id == key; }))
            return {};
        keys.push_back(key);
        if (separator == std::string::npos) break;
        start = separator + 1;
    }
    return keys;
}

template<class AllHeld>
bool recoilInputHeld(const std::string& binding, bool bound, AllHeld allHeld)
{
    if (binding == "None") return bound;
    const auto keys = recoilInputKeys(binding);
    return !keys.empty() && allHeld(keys);
}

// Poll only physical bindings. "Always active" can select an aim profile but cannot hold a recoil hotkey.
template<class Held>
bool recoilHotkeyHeld(const std::vector<std::string>& keys, bool chord, Held held)
{
    const auto physical = [&](const std::string& key) {
        return !key.empty() && key != "None" && key.find(u8"始终活跃") == std::string::npos && held(key);
    };
    if (chord) return keys.size() == 2 && keys[0] != keys[1] && physical(keys[0]) && physical(keys[1]);
    return std::any_of(keys.begin(), keys.end(), physical);
}

class AimpointRecoilGate
{
public:
    double update(bool aimEnabled, bool fireHeld, int64_t nowMs,
                  double speedPxPerSec, double maximumPx, int profile = 0, int trigger = 0, int weapon = 0)
    {
        if (!aimEnabled || !fireHeld || nowMs <= 0 ||
            !std::isfinite(speedPxPerSec) || !std::isfinite(maximumPx))
        {
            reset();
            return 0.0;
        }
        if (!active_ || nowMs < startedMs_ || profile != profile_ || trigger != trigger_ || weapon != weapon_)
        {
            active_ = true;
            startedMs_ = nowMs;
            profile_ = profile;
            trigger_ = trigger;
            weapon_ = weapon;
        }
        const double heldSec = static_cast<double>(nowMs - startedMs_) / 1000.0;
        return std::min(std::max(0.0, maximumPx),
                        std::max(0.0, speedPxPerSec) * heldSec);
    }

    void reset()
    {
        active_ = false;
        startedMs_ = 0;
    }

private:
    bool active_ = false;
    int64_t startedMs_ = 0;
    int profile_ = 0;
    int trigger_ = 0;
    int weapon_ = 0;
};

} // namespace runtime
