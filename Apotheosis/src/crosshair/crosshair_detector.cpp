#include "crosshair_detector.h"
#include "am_centroid.h"
#include "unified_color.h"
#include "unified_color_cpu.h"
#include "compact_reticle_cpu.h"
#include "legacy_saliency_cpu.h"
#include "nearest_contour_cpu.h"
#include "fast_component_crosshair.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace crosshair
{

namespace
{

inline int clamp_byte(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

// 颜色档 → 统一档。精确HSV = 严格按范围；不勾 = 保留 kUnifiedRelax 的
// "低画质容限"（S/V 下限放宽），这条语义现在 CPU 和 GPU 完全一致。
int to_unified_bands(const std::vector<CrosshairColorBand>& colors, UnifiedBand* out)
{
    int n = 0;
    for (const auto& c : colors)
    {
        if (!c.enabled || n >= kUnifiedMaxBands)
            continue;
        UnifiedBand& b = out[n++];
        b.h_low  = clamp_byte(c.h_low,  0, 179);
        b.h_high = clamp_byte(c.h_high, 0, 179);
        b.s_min  = clamp_byte(c.s_min,  0, 255);
        b.s_max  = clamp_byte(c.s_max,  0, 255);
        b.v_min  = clamp_byte(c.v_min,  0, 255);
        b.v_max  = clamp_byte(c.v_max,  0, 255);
        b.relax  = c.exact_hsv ? 0 : 1;
    }
    return n;
}

}

std::vector<CrosshairColorBand> default_red_bands()
{
    CrosshairColorBand low;
    low.name = "Red-Low";
    low.h_low = 0;
    low.h_high = 10;
    low.s_min = 80;
    low.v_min = 80;

    CrosshairColorBand high;
    high.name = "Red-High";
    high.h_low = 160;
    high.h_high = 179;
    high.s_min = 80;
    high.v_min = 80;

    return { low, high };
}

cv::Rect crosshair_search_roi(cv::Size frame, const CrosshairDetectorSettings& settings)
{
    if (frame.width < 4 || frame.height < 4) return {};
    if (settings.algorithm == 3 || settings.reticles) {
        const int w = std::clamp(settings.rect_w, 4, kUnifiedMaxRoiSide);
        const int h = std::clamp(settings.rect_h, 4, kUnifiedMaxRoiSide);
        // Clip at image edges rather than shifting the window to another area.
        return cv::Rect(frame.width / 2 - w / 2,
                        frame.height / 2 + std::clamp(settings.offset_y, -2048, 2048) - h / 2,
                        w, h) & cv::Rect(0, 0, frame.width, frame.height);
    }
    const auto roi = settings.full_range || settings.reticles || settings.algorithm == 2 || settings.algorithm == 4
        ? unifiedRoi(frame.width, frame.height, settings.rect_w, settings.rect_h, settings.offset_y)
        : reticleRoi(frame.width, frame.height, settings.rect_w, settings.rect_h, settings.offset_y);
    return {roi.x, roi.y, roi.w, roi.h};
}

std::optional<cv::Point2f> CrosshairDetector::detect_region(
    const cv::Mat& region, cv::Size frame, const CrosshairDetectorSettings& settings) const
{
    const auto roi = crosshair_search_roi(frame, settings);
    if (!settings.enabled || region.empty() || region.type() != CV_8UC3 ||
        roi.width < 4 || roi.height < 4 || region.size() != roi.size()) return std::nullopt;
    if (settings.reticles)return fastComponentCrosshair(region,roi,frame,settings);
    if (settings.algorithm == 2)
        return legacy_detail::detect(region, roi, settings);
    if (settings.algorithm == 3)
        return nearestContourDetect(region, roi,
            {frame.width / 2, frame.height / 2 + std::clamp(settings.offset_y, -2048, 2048)}, settings.colors);
    if (settings.algorithm == 4)
        return fastComponentCrosshair(region,roi,frame,settings);
    return std::nullopt;
}

std::optional<cv::Point2f> CrosshairDetector::detect(
    const cv::Mat& bgrFrame,
    const CrosshairDetectorSettings& settings) const
{
    if (!settings.enabled || bgrFrame.empty() || bgrFrame.type() != CV_8UC3)
        return std::nullopt;

    if (settings.reticles || settings.algorithm == 2 || settings.algorithm == 3 || settings.algorithm == 4) {
        const auto roi = crosshair_search_roi(bgrFrame.size(), settings);
        if (roi.width < 4 || roi.height < 4) return std::nullopt;
        return detect_region(bgrFrame(roi), bgrFrame.size(), settings);
    }

    UnifiedBand bands[kUnifiedMaxBands];
    const int band_count = to_unified_bands(settings.colors, bands);
    if (!band_count) return std::nullopt;

    const UnifiedRoi roi = reticleRoi(bgrFrame.cols, bgrFrame.rows,
        settings.rect_w, settings.rect_h, settings.offset_y, settings.full_range);
    if (roi.w < 4 || roi.h < 4) return std::nullopt;

    // Both algorithms require actual reticle geometry. An arbitrary small
    // red component (impact sparks/flames) cannot establish a centroid hit.
    const UnifiedResult result = compactReticleDetectCpu(
        bgrFrame.ptr<unsigned char>(0), static_cast<int>(bgrFrame.step),
        bgrFrame.cols, bgrFrame.rows, roi, bands, band_count,
        settings.min_pixel_count,
        unifiedRoi(bgrFrame.cols, bgrFrame.rows,
                   settings.rect_w, settings.rect_h, settings.offset_y), settings.full_range);
    if (!result.found) return std::nullopt;

    if (settings.algorithm == 1)
        return cv::Point2f(static_cast<float>(amCentroidCoordinate(result.sumX, result.count)),
                           static_cast<float>(amCentroidCoordinate(result.sumY, result.count)));

    return cv::Point2f(unifiedCentroidX(result.sumX, result.count),
                       unifiedCentroidY(result.sumY, result.count));
}

}
