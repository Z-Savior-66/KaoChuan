#ifndef CROSSHAIR_DETECTOR_H
#define CROSSHAIR_DETECTOR_H

#include <opencv2/opencv.hpp>
#include <optional>
#include <string>
#include <vector>
#include "reticle_templates.h"

namespace crosshair
{

struct CrosshairColorBand
{
    std::string name = "Red-Low";
    bool enabled = true;
    bool exact_hsv = false;
    int h_low  = 0;
    int h_high = 10;
    int s_min  = 120;
    int s_max  = 255;
    int v_min  = 120;
    int v_max  = 255;
};

struct CrosshairDetectorSettings
{
    bool enabled = false;

    int rect_w = 64;
    int rect_h = 64;
    int offset_y = 0;

    std::vector<CrosshairColorBand> colors;

    int algorithm = 0; // 0/1: optical, 2: legacy saliency, 3: nearest contour, 4: fast components
    bool full_range = false;
    int min_pixel_count = 4;

    int close_radius = 1;
    std::shared_ptr<const ReticleSelection> reticles;
};

std::vector<CrosshairColorBand> default_red_bands();

// All callers use the same geometry, including CPU processing of a retained
// GPU frame's ROI. The contour algorithm uses a screen-centred window.
cv::Rect crosshair_search_roi(cv::Size frame, const CrosshairDetectorSettings& settings);

class CrosshairDetector
{
public:
    std::optional<cv::Point2f> detect(const cv::Mat& bgrFrame,
                                      const CrosshairDetectorSettings& settings) const;

    // Algorithms 2/3/4 operate on an already cropped search window. Coordinates
    // are returned in the original frame, never in the downloaded ROI.
    std::optional<cv::Point2f> detect_region(const cv::Mat& region, cv::Size frame,
                                           const CrosshairDetectorSettings& settings) const;
};

}

#endif // CROSSHAIR_DETECTOR_H
