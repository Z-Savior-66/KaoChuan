#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace crosshair {

struct HitmarkerSuppressionResult {
    bool detected = false;
    int cx = 0;
    int cy = 0;
    int erasedPixels = 0;
};

// Detects and surgically erases 4-arm diagonal (45°/135°) hitmarker X flashes
// from a binary crosshair mask, while preserving:
// - center reticle dots (r <= 2)
// - horizontal/vertical crosshair arms (+)
// - chevrons (^ only has 2 diagonal arms, never 4)
// - solid circles/blobs (inter-arm gaps are filled, rejected by sparsity check)
inline HitmarkerSuppressionResult suppressHitmarkerX(
    unsigned char* mask, int w, int h, double refX, double refY)
{
    HitmarkerSuppressionResult res;
    if (!mask || w < 16 || h < 16) return res;

    auto at = [&](int x, int y) -> bool {
        return x >= 0 && y >= 0 && x < w && y < h && mask[y * w + x] != 0;
    };
    auto diagHit = [&](int cx, int cy, int sx, int sy, int r) -> bool {
        const int x = cx + sx * r;
        const int y = cy + sy * r;
        return at(x, y) || at(x + sx, y) || at(x, y + sy);
    };

    auto scoreCenter = [&](int cx, int cy, int& outMaxR) -> int {
        constexpr std::array<std::pair<int, int>, 4> kDirs = {{{1, 1}, {-1, -1}, {1, -1}, {-1, 1}}};
        std::array<int, 4> armHits{};
        std::array<int, 4> armMaxR{};
        for (int k = 0; k < 4; ++k) {
            int misses = 0;
            int hits = 0;
            int maxR = 0;
            bool started = false;
            for (int r = 3; r <= 24; ++r) {
                if (diagHit(cx, cy, kDirs[k].first, kDirs[k].second, r)) {
                    ++hits;
                    maxR = r;
                    started = true;
                    misses = 0;
                } else if (started) {
                    if (++misses >= 3) break;
                } else if (r > 9) {
                    break;
                }
            }
            armHits[k] = hits;
            armMaxR[k] = maxR;
        }
        const int minArm = std::min({armHits[0], armHits[1], armHits[2], armHits[3]});
        const int totalDiag = armHits[0] + armHits[1] + armHits[2] + armHits[3];
        if (minArm < 3 || totalDiag < 16) return 0;

        // Sparsity guard: check 8 off-diagonal, off-axis gap probes (at ~22.5° / 67.5°)
        // A true hitmarker X has empty space between its 4 diagonal arms, whereas a
        // solid circle or large bright blob fills these gaps.
        const int probeR = std::clamp(std::max({armMaxR[0], armMaxR[1], armMaxR[2], armMaxR[3]}) * 2 / 3, 5, 16);
        const int pLong = probeR;
        const int pShort = std::max(2, probeR * 4 / 10);
        const std::array<std::pair<int, int>, 8> kGaps = {{
            {pLong, pShort}, {pLong, -pShort}, {-pLong, pShort}, {-pLong, -pShort},
            {pShort, pLong}, {-pShort, pLong}, {pShort, -pLong}, {-pShort, -pLong}
        }};
        int gapHits = 0;
        for (const auto& g : kGaps) {
            if (at(cx + g.first, cy + g.second)) ++gapHits;
        }
        if (gapHits > 3) return 0;

        outMaxR = std::max({armMaxR[0], armMaxR[1], armMaxR[2], armMaxR[3]});
        return totalDiag * 4 + minArm * 6 - gapHits * 8;
    };

    const int baseX = std::clamp(int(std::lround(refX)), 4, w - 5);
    const int baseY = std::clamp(int(std::lround(refY)), 4, h - 5);
    const int searchR = std::min(16, std::min(w, h) / 4);

    int bestScore = 0;
    int bestX = baseX, bestY = baseY, bestMaxR = 0;

    // Coarse 2px grid search around reference center
    for (int dy = -searchR; dy <= searchR; dy += 2) {
        const int cy = baseY + dy;
        if (cy < 4 || cy >= h - 4) continue;
        for (int dx = -searchR; dx <= searchR; dx += 2) {
            const int cx = baseX + dx;
            if (cx < 4 || cx >= w - 4) continue;
            int maxR = 0;
            const int s = scoreCenter(cx, cy, maxR);
            if (s > bestScore) {
                bestScore = s;
                bestX = cx;
                bestY = cy;
                bestMaxR = maxR;
            }
        }
    }

    if (bestScore <= 0) return res;

    // Fine 1px refinement around best coarse center
    const int coarseX = bestX, coarseY = bestY;
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            if (dx == 0 && dy == 0) continue;
            const int cx = coarseX + dx, cy = coarseY + dy;
            if (cx < 4 || cy < 4 || cx >= w - 4 || cy >= h - 4) continue;
            int maxR = 0;
            const int s = scoreCenter(cx, cy, maxR);
            if (s > bestScore) {
                bestScore = s;
                bestX = cx;
                bestY = cy;
                bestMaxR = maxR;
            }
        }
    }

    // Surgically erase ONLY the 4 diagonal arm bands (r >= 3..R, | |dx| - |dy| | <= 2),
    // leaving center dot (r <= 2) and horizontal/vertical crosshair axes untouched.
    const int R = std::clamp(bestMaxR + 2, 6, 26);
    int erased = 0;
    for (int dy = -R; dy <= R; ++dy) {
        const int y = bestY + dy;
        if (y < 0 || y >= h) continue;
        const int ady = std::abs(dy);
        for (int dx = -R; dx <= R; ++dx) {
            const int x = bestX + dx;
            if (x < 0 || x >= w) continue;
            const int adx = std::abs(dx);
            const int r = std::max(adx, ady);
            if (r < 3 || r > R) continue;
            // Never erase horizontal/vertical reticle arms
            if (adx <= 1 || ady <= 1) continue;
            // Erase pixels lying on the 45°/135° diagonal band
            if (std::abs(adx - ady) <= 2) {
                const int idx = y * w + x;
                if (mask[idx]) {
                    mask[idx] = 0;
                    ++erased;
                }
            }
        }
    }

    res.detected = erased > 0;
    res.cx = bestX;
    res.cy = bestY;
    res.erasedPixels = erased;
    return res;
}

} // namespace crosshair
