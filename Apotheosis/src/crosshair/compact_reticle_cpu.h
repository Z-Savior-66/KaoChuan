#pragma once

#include "compact_reticle.h"
#include "hitmarker_filter.h"
#include "unified_color_cpu.h"
#include <vector>

namespace crosshair {

inline UnifiedResult compactReticleDetectCpu(const unsigned char* bgr, int step,
    int frameW, int frameH, const UnifiedRoi& roi, const UnifiedBand* bands, int bandCount, int minPixels,
    UnifiedRoi dotRoi = {}, bool fullRange = false)
{
    UnifiedResult out;
    if (!bgr || !bands || bandCount <= 0 || roi.w < 4 || roi.h < 4 || step < frameW * 3 ||
        roi.x < 0 || roi.y < 0 || roi.x + roi.w > frameW || roi.y + roi.h > frameH ||
        roi.w > kUnifiedMaxRoiSide || roi.h > kUnifiedMaxRoiSide) return out;
    if (bandCount > kUnifiedMaxBands) bandCount = kUnifiedMaxBands;
    if (dotRoi.w <= 0 || dotRoi.h <= 0) dotRoi = roi;
    const auto seedAllowed = [&](int x,int y) {return !fullRange || reticleSearchContains(roi.x+x,roi.y+y,dotRoi);};
    if (reticleHipCrossPresent(bgr, step, frameW, frameH, frameW / 2, frameH / 2)) return out;
    const bool whiteEnabled = reticleWhiteEnabled(bands, bandCount);
    const bool darkEnabled = reticleDarkEnabled(bands, bandCount);
    if (whiteEnabled) {
        ReticleCandidate bestWhite;
        int winner = -1;
        for (int y=0;y<roi.h;++y) for (int x=0;x<roi.w;++x) {
            if (!seedAllowed(x,y)) continue;
            const auto c = longWhiteReticleCandidate(bgr,step,frameW,frameH,
                roi.x,roi.y,roi.w,x,y,frameW/2,frameH/2,minPixels, fullRange);
            if (c.key > bestWhite.key) { bestWhite = c; winner = y * roi.w + x; }
        }
        if (winner >= 0) {
            out.found = true; out.count = bestWhite.count;
            out.sumX = bestWhite.sumX + roi.x * bestWhite.count;
            out.sumY = bestWhite.sumY + roi.y * bestWhite.count;
            out.seedX = roi.x + winner % roi.w; out.seedY = roi.y + winner / roi.w;
            return out;
        }
    }
    if (darkEnabled) {
        ReticleCandidate bestBlack;
        int winner = -1;
        for (int y=0;y<roi.h;++y) for (int x=0;x<roi.w;++x) {
            if (!seedAllowed(x,y)) continue;
            const auto c = longBlackReticleCandidate(bgr,step,frameW,frameH,
                roi.x,roi.y,roi.w,x,y,frameW/2,frameH/2,minPixels, fullRange);
            if (c.key > bestBlack.key) { bestBlack = c; winner = y * roi.w + x; }
        }
        if (winner >= 0) {
            out.found = true; out.count = bestBlack.count;
            out.sumX = bestBlack.sumX + roi.x * bestBlack.count;
            out.sumY = bestBlack.sumY + roi.y * bestBlack.count;
            out.seedX = roi.x + winner % roi.w; out.seedY = roi.y + winner / roi.w;
            return out;
        }
    }
    struct Scratch {
        std::vector<unsigned char> mask;
        std::vector<unsigned short> quality;
    };
    static thread_local Scratch scratch;
    scratch.mask.resize(static_cast<size_t>(roi.w) * roi.h);
    scratch.quality.resize(static_cast<size_t>(roi.w) * roi.h);
    const auto box = reticleColorBox(bands, bandCount);
    int hits = 0, colorHits = 0;
    for (int y = 0; y < roi.h; ++y) {
        const auto* row = bgr + static_cast<size_t>(roi.y + y) * step + roi.x * 3;
        for (int x = 0; x < roi.w; ++x) {
            const auto* p = row + x * 3;
            scratch.quality[y * roi.w + x] = static_cast<unsigned short>(
                reticlePixelQuality(p[0], p[1], p[2]));
            const bool hit = reticleColorMatchBgr(bands, bandCount, box, p[0], p[1], p[2]);
            const bool dark = darkEnabled && reticleDarkInTrackingArea(roi.x + x, roi.y + y, frameW, frameH, fullRange) &&
                reticleDarkStroke(bgr, step, frameW, frameH, roi.x + x, roi.y + y);
            const bool dot = hit && (fullRange || reticleDotSeedArea(roi.x + x, roi.y + y, dotRoi));
            scratch.mask[y * roi.w + x] = static_cast<unsigned char>((hit ? 1 : 0) | (dark ? 2 : 0) | (dot ? 8 : 0));
            hits += hit || dark;
            colorHits += hit;
        }
    }
    if (colorHits >= 16) {
        static thread_local std::vector<unsigned char> hmMask;
        hmMask.resize(scratch.mask.size());
        for (size_t i = 0; i < scratch.mask.size(); ++i)
            hmMask[i] = (scratch.mask[i] & 1) ? 255 : 0;
        const auto hm = suppressHitmarkerX(hmMask.data(), roi.w, roi.h,
            frameW * 0.5 - roi.x, frameH * 0.5 - roi.y);
        if (hm.detected) {
            colorHits = 0;
            for (size_t i = 0; i < scratch.mask.size(); ++i) {
                if ((scratch.mask[i] & 1) && !hmMask[i])
                    scratch.mask[i] &= static_cast<unsigned char>(~(1 | 8));
                if (scratch.mask[i] & 1) ++colorHits;
            }
        }
    }
    ReticleCandidate best;
    int winner = -1;
    const auto finish = [&](const ReticleCandidate& c, int index) {
        UnifiedResult result;
        if (index < 0) return result;
        result.found = true; result.count = c.count;
        result.sumX = c.sumX + roi.x * c.count;
        result.sumY = c.sumY + roi.y * c.count;
        result.seedX = roi.x + index % roi.w;
        result.seedY = roi.y + index / roi.w;
        return result;
    };
    if (colorHits >= 32) {
        for (int y = 21; y + 21 < roi.h; ++y) for (int x = 21; x + 21 < roi.w; ++x) {
            if (!seedAllowed(x,y)) continue;
            const auto c = largeRingCandidate(scratch.mask.data(), roi.w, roi.h, x, y,
                roi.x, roi.y, frameW / 2, frameH / 2, minPixels, 1, fullRange);
            if (c.key > best.key) { best = c; winner = y * roi.w + x; }
        }
        if (winner >= 0) return finish(best, winner);
        for (int y = 9; y + 9 < roi.h; ++y) for (int x = 9; x + 9 < roi.w; ++x) {
            if (!seedAllowed(x,y)) continue;
            const auto c = shapedReticleCandidate(scratch.mask.data(), roi.w, roi.h,
                roi.x, roi.y, x, y, frameW / 2, frameH / 2, minPixels, 1, true, fullRange);
            if (c.key > best.key) { best = c; winner = y * roi.w + x; }
        }
        if (winner >= 0) return finish(best, winner);
    }
    for (int y = 0; y < roi.h; ++y) for (int x = 0; x < roi.w; ++x) {
            if (!seedAllowed(x,y)) continue;
        if (!(scratch.mask[y * roi.w + x] & 8)) continue;
        auto c = compactReticleCandidate(scratch.mask.data(), roi.w, roi.h, bgr, step,
            roi.x, roi.y, x, y, frameW / 2, frameH / 2, minPixels,
            false, scratch.quality.data(), fullRange);
        if (fullRange && !reticleCandidateInRoi(c,roi.x,roi.y,dotRoi)) c = {};
        if (!c.key) c = compactReticleCandidate(scratch.mask.data(), roi.w, roi.h, bgr, step,
            roi.x, roi.y, x, y, frameW / 2, frameH / 2, minPixels,
            true, scratch.quality.data(), fullRange);
        if ((!fullRange || reticleCandidateInRoi(c,roi.x,roi.y,dotRoi)) && c.key > best.key) { best = c; winner = y * roi.w + x; }
    }
    const bool teeOnly = best.key != 0;
    if (!teeOnly) {
        for (int y = 0; y < roi.h; ++y) {
            const auto* row = bgr + static_cast<size_t>(roi.y + y) * step + roi.x * 3;
            for (int x = 0; x < roi.w; ++x) {
                if (!reticleSoftInTrackingArea(roi.x + x, roi.y + y, frameW, frameH, fullRange)) continue;
                const auto* p = row + x * 3;
                if (!reticleSoftColorMatchBgr(bands, bandCount, p[0], p[1], p[2])) continue;
                auto& m = scratch.mask[y * roi.w + x];
                if (!m) ++hits;
                m |= 4;
            }
        }
        if (hits < (minPixels > 4 ? minPixels : 4)) return out;
    }
    if (!teeOnly || (colorHits >= 15 && colorHits < 32)) {
        for (int y = 9; y + 9 < roi.h; ++y) for (int x = 9; x + 9 < roi.w; ++x) {
            if (!seedAllowed(x,y)) continue;
            for (unsigned char channel : {1, 4, 2}) {
                if (teeOnly && channel != 1) continue;
                if (channel == 2 && !darkEnabled) continue;
                const auto c = shapedReticleCandidate(scratch.mask.data(), roi.w, roi.h,
                    roi.x, roi.y, x, y, frameW / 2, frameH / 2, minPixels, channel, teeOnly, fullRange);
                if (c.key > best.key) { best = c; winner = y * roi.w + x; }
            }
        }
    }
    return finish(best, winner);
}

} // namespace crosshair
