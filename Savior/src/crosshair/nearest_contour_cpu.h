#pragma once

#include "crosshair_detector.h"
#include "hitmarker_filter.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace crosshair {

// Python round(): ties go to the nearest even integer, independent of the
// process floating-point rounding mode. Round locally before adding the ROI.
inline int contourRoundEven(double value)
{
    const int lo = static_cast<int>(std::floor(value));
    const double fraction = value - lo;
    return lo + (fraction > 0.5 || (fraction == 0.5 && lo % 2 != 0));
}

// SuperAI 2.8.9 find_aim_backup / Centroid, reconstructed in
// Desktop/SuperAI (2)/_re/find_aim_reconstructed.py.
inline std::optional<cv::Point2f> nearestContourDetect(
    const cv::Mat& region, const cv::Rect& roi, cv::Point reference,
    const std::vector<CrosshairColorBand>& bands)
{
    cv::Mat hsv, mask = cv::Mat::zeros(region.size(), CV_8UC1), scratch;
    cv::cvtColor(region, hsv, cv::COLOR_BGR2HSV);
    bool active = false;
    for (const auto& band : bands) {
        if (!band.enabled) continue;
        active = true;
        const int lo = std::clamp(band.h_low, 0, 179);
        const int hi = std::clamp(band.h_high, 0, 179);
        const int s = std::clamp(band.s_min, 0, 255);
        const int v = std::clamp(band.v_min, 0, 255);
        const int sMax = std::clamp(band.s_max, 0, 255);
        const int vMax = std::clamp(band.v_max, 0, 255);
        // A wrapping project band is equivalent to two SuperAI HSV ranges.
        cv::inRange(hsv, cv::Scalar(lo, s, v), cv::Scalar(lo <= hi ? hi : 179, sMax, vMax), scratch);
        cv::bitwise_or(mask, scratch, mask);
        if (lo > hi) {
            cv::inRange(hsv, cv::Scalar(0, s, v), cv::Scalar(hi, sMax, vMax), scratch);
            cv::bitwise_or(mask, scratch, mask);
        }
    }
    if (!active) return std::nullopt;
    suppressHitmarkerX(mask.data, mask.cols, mask.rows, reference.x - roi.x, reference.y - roi.y);
    // Preserve the even kernel's (+1,+1) shift and OpenCV border behaviour.
    cv::morphologyEx(mask, mask, cv::MORPH_OPEN, cv::Mat::ones(2, 2, CV_8UC1));
    std::vector<std::vector<cv::Point>> contours;
    cv::findContours(mask, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);
    double bestDistance = std::numeric_limits<double>::infinity();
    std::optional<cv::Point2f> best;
    for (const auto& contour : contours) {
        const auto m = cv::moments(contour);
        if (m.m00 == 0 || cv::contourArea(contour) <= 0) continue;
        const double x = m.m10 / m.m00, y = m.m01 / m.m00;
        const double dx = x - (reference.x - roi.x), dy = y - (reference.y - roi.y);
        const double distance = dx * dx + dy * dy;
        if (distance < bestDistance) {
            bestDistance = distance;
            best = cv::Point2f(static_cast<float>(contourRoundEven(x) + roi.x),
                               static_cast<float>(contourRoundEven(y) + roi.y));
        }
    }
    return best;
}
} // namespace crosshair
