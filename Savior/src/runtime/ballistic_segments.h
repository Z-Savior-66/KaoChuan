#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>
#include "config/config.h"

namespace runtime::ballistics {

struct QuickSegment {
    int durationMs = 500;
    double dxPerStep = 0.0;  // counts per step (positive = right, negative = left)
    double dyPerStep = 2.0;  // counts per step (positive = down)
};

inline std::vector<BallisticStep> buildSegmentedSteps(
    const std::vector<QuickSegment>& segments,
    int stepMs = 8,
    double masterScale = 1.0) {
    stepMs = std::clamp(stepMs, 1, 100);
    masterScale = std::clamp(masterScale, 0.1, 5.0);
    std::vector<BallisticStep> out;
    double accX = 0.0, accY = 0.0;
    int pendingWait = 0;
    for (const auto& seg : segments) {
        if (seg.durationMs <= 0) continue;
        const int count = std::max(1, int(std::round(double(seg.durationMs) / stepMs)));
        const double sx = seg.dxPerStep * masterScale;
        const double sy = seg.dyPerStep * masterScale;
        for (int i = 0; i < count; ++i) {
            accX += sx;
            accY += sy;
            const int ix = int(std::round(accX));
            const int iy = int(std::round(accY));
            accX -= ix;
            accY -= iy;
            pendingWait += stepMs;
            if (ix != 0 || iy != 0 || (i + 1 == count && out.empty())) {
                out.push_back(BallisticStep{pendingWait, std::clamp(ix, -2048, 2048), std::clamp(iy, -2048, 2048)});
                pendingWait = 0;
            }
        }
    }
    return out;
}

inline std::array<QuickSegment, 4> summarizeToSegments(
    const std::vector<BallisticStep>& steps,
    int stepMs = 20) {
    std::array<QuickSegment, 4> out{{
        {300, 0.0, 2.5},
        {500, 0.0, 2.0},
        {700, 0.0, 1.8},
        {1000, 0.0, 1.5},
    }};
    if (steps.empty()) return out;
    stepMs = std::clamp(stepMs, 1, 100);
    int totalMs = 0;
    for (const auto& s : steps) totalMs += std::max(1, s.waitMs);
    if (totalMs <= 0) return out;
    const std::array<double, 4> bounds{0.15, 0.40, 0.70, 1.00};
    std::array<int, 4> segDur{};
    std::array<double, 4> sumX{}, sumY{};
    int t = 0;
    for (const auto& s : steps) {
        const int w = std::max(1, s.waitMs);
        const double mid = (t + w * 0.5) / double(totalMs);
        int idx = 3;
        for (int b = 0; b < 4; ++b) {
            if (mid <= bounds[b]) { idx = b; break; }
        }
        segDur[idx] += w;
        sumX[idx] += s.dx;
        sumY[idx] += s.dy;
        t += w;
    }
    for (int b = 0; b < 4; ++b) {
        out[b].durationMs = std::max(stepMs, segDur[b]);
        const double nSteps = std::max(1.0, double(out[b].durationMs) / double(stepMs));
        out[b].dxPerStep = std::round((sumX[b] / nSteps) * 100.0) / 100.0;
        out[b].dyPerStep = std::round((sumY[b] / nSteps) * 100.0) / 100.0;
    }
    return out;
}

}  // namespace runtime::ballistics
