#pragma once
// Original saliency algorithm restored from 75e3d5c's parent.
// Keep its scoring, morphology and weighting independent of optical detection.
#include "crosshair_detector.h"
#include "hitmarker_filter.h"
#include <algorithm>
#include <cstdint>

namespace crosshair::legacy_detail {
inline int clamp_byte(int v, int lo, int hi) { return std::clamp(v, lo, hi); }
enum class ColorCategory {
    Red,
    Green,
    Cyan,
    Purple,
    Yellow,
    GenericHsv
};

inline ColorCategory classify_band(const CrosshairColorBand& b) {
    int h_mid = (b.h_low + b.h_high) / 2;
    if ((b.h_low <= 15 && b.h_high <= 20) || b.h_low >= 155) return ColorCategory::Red;
    if (h_mid >= 35 && h_mid <= 85) return ColorCategory::Green;
    if (h_mid > 85 && h_mid <= 110) return ColorCategory::Cyan;
    if (h_mid > 110 && h_mid <= 155) return ColorCategory::Purple;
    if (h_mid > 15 && h_mid < 35) return ColorCategory::Yellow;
    return ColorCategory::GenericHsv;
}

inline void compute_robust_saliency_map(const cv::Mat& bgr,
                                 const std::vector<CrosshairColorBand>& bands,
                                 cv::Mat& out_saliency)
{
    out_saliency.create(bgr.size(), CV_8UC1);
    out_saliency.setTo(0);

    const int rows = bgr.rows;
    const int cols = bgr.cols;

    std::vector<ColorCategory> active_cats;
    bool has_custom_hsv = false;
    for (const auto& b : bands) {
        if (!b.enabled) continue;
        if (b.exact_hsv) {
            has_custom_hsv = true;
            continue;
        }
        ColorCategory cat = classify_band(b);
        if (cat == ColorCategory::GenericHsv) has_custom_hsv = true;
        if (std::find(active_cats.begin(), active_cats.end(), cat) == active_cats.end()) {
            active_cats.push_back(cat);
        }
    }

    for (int r = 0; r < rows && !active_cats.empty(); ++r) {
        const uint8_t* ptr_bgr = bgr.ptr<uint8_t>(r);
        uint8_t* ptr_out = out_saliency.ptr<uint8_t>(r);

        for (int c = 0; c < cols; ++c) {
            const int b = ptr_bgr[0];
            const int g = ptr_bgr[1];
            const int red = ptr_bgr[2];
            ptr_bgr += 3;

            int max_resp = 0;

            for (ColorCategory cat : active_cats) {
                int resp = 0;
                switch (cat) {
                case ColorCategory::Red: {
                    int max_gb = std::max(g, b);
                    int diff = red - max_gb;
                    if (diff > 15 && red > 40) {
                        resp = (diff * 255) / std::max(1, red);
                    }
                    break;
                }
                case ColorCategory::Green: {
                    int max_rb = std::max(red, b);
                    int diff = g - max_rb;
                    if (diff > 15 && g > 40) {
                        resp = (diff * 255) / std::max(1, g);
                    }
                    break;
                }
                case ColorCategory::Cyan: {
                    int min_gb = std::min(g, b);
                    int diff = min_gb - red;
                    if (diff > 15 && min_gb > 40) {
                        resp = (diff * 255) / std::max(1, min_gb);
                    }
                    break;
                }
                case ColorCategory::Purple: {
                    int min_rb = std::min(red, b);
                    int diff = min_rb - g;
                    if (diff > 15 && min_rb > 40) {
                        resp = (diff * 255) / std::max(1, min_rb);
                    }
                    break;
                }
                case ColorCategory::Yellow: {
                    int min_rg = std::min(red, g);
                    int diff = min_rg - b;
                    if (diff > 15 && min_rg > 40) {
                        resp = (diff * 255) / std::max(1, min_rg);
                    }
                    break;
                }
                default:
                    break;
                }

                if (resp > max_resp) max_resp = resp;
            }

            ptr_out[c] = static_cast<uint8_t>(clamp_byte(max_resp, 0, 255));
        }
    }

    if (has_custom_hsv) {
        cv::Mat hsv;
        cv::cvtColor(bgr, hsv, cv::COLOR_BGR2HSV);
        cv::Mat hsv_mask = cv::Mat::zeros(hsv.size(), CV_8UC1);
        cv::Mat scratch;
        for (const auto& b : bands) {
            if (!b.enabled || (!b.exact_hsv &&
                               classify_band(b) != ColorCategory::GenericHsv)) continue;
            int h_lo = clamp_byte(b.h_low,  0, 179);
            int h_hi = clamp_byte(b.h_high, 0, 179);
            int s_lo = clamp_byte(std::max(0, b.s_min - (b.exact_hsv ? 0 : 30)), 0, 255);
            int s_hi = clamp_byte(b.s_max,  0, 255);
            int v_lo = clamp_byte(std::max(0, b.v_min - (b.exact_hsv ? 0 : 30)), 0, 255);
            int v_hi = clamp_byte(b.v_max,  0, 255);

            cv::inRange(hsv,
                        cv::Scalar(std::min(h_lo, h_hi), s_lo, v_lo),
                        cv::Scalar(std::max(h_lo, h_hi), s_hi, v_hi),
                        scratch);
            cv::bitwise_or(hsv_mask, scratch, hsv_mask);
        }
        cv::bitwise_or(out_saliency, hsv_mask, out_saliency);
    }
}

inline std::optional<cv::Point2f> detect(const cv::Mat& region, const cv::Rect& roi,
    const CrosshairDetectorSettings& settings)
{
    cv::Mat saliency;
    compute_robust_saliency_map(region, settings.colors, saliency);

    cv::Mat binary_mask;
    double max_val = 0;
    cv::minMaxLoc(saliency, nullptr, &max_val);
    if (max_val < 35.0) {
        return std::nullopt;
    }

    const double adaptive_thresh = std::max(30.0, max_val * 0.40);
    cv::threshold(saliency, binary_mask, adaptive_thresh, 255, cv::THRESH_BINARY);
    suppressHitmarkerX(binary_mask.data, binary_mask.cols, binary_mask.rows,
                       binary_mask.cols * 0.5, binary_mask.rows * 0.5);

    static const cv::Mat openKernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(3, 3));
    cv::morphologyEx(binary_mask, binary_mask, cv::MORPH_OPEN, openKernel);

    if (settings.close_radius > 0) {
        const int r = std::min(settings.close_radius, 5);
        const int k = 2 * r + 1;
        cv::Mat closeKernel = cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(k, k));
        cv::morphologyEx(binary_mask, binary_mask, cv::MORPH_CLOSE, closeKernel);
    }

    cv::Mat labels, stats, centroids;
    int num_labels = cv::connectedComponentsWithStats(binary_mask, labels, stats, centroids, 8, CV_32S);
    if (num_labels <= 1) return std::nullopt;

    const float roi_cx = roi.width * 0.5f;
    const float roi_cy = roi.height * 0.5f;
    const float max_dist_sq = (roi.width * 0.5f) * (roi.width * 0.5f) + (roi.height * 0.5f) * (roi.height * 0.5f);

    int best_label = -1;
    double best_score = -1e9;

    const int min_pixels = std::max(2, settings.min_pixel_count);
    const int max_allowed_pixels = static_cast<int>(roi.width * roi.height * 0.35f);

    for (int label = 1; label < num_labels; ++label) {
        int area = stats.at<int>(label, cv::CC_STAT_AREA);
        if (area < min_pixels || area > max_allowed_pixels) continue;

        int bw = stats.at<int>(label, cv::CC_STAT_WIDTH);
        int bh = stats.at<int>(label, cv::CC_STAT_HEIGHT);

        float aspect = static_cast<float>(std::max(bw, bh)) / std::max(1, std::min(bw, bh));
        if (aspect > 4.5f) continue;

        float c_x = static_cast<float>(centroids.at<double>(label, 0));
        float c_y = static_cast<float>(centroids.at<double>(label, 1));

        float dx = c_x - roi_cx;
        float dy = c_y - roi_cy;
        float dist_sq = dx * dx + dy * dy;

        double dist_penalty = (dist_sq / (max_dist_sq + 1e-5)) * 100.0;
        double size_bonus = 20.0 - std::abs(area - 16);
        double score = -dist_penalty + size_bonus;

        if (score > best_score) {
            best_score = score;
            best_label = label;
        }
    }

    if (best_label == -1) return std::nullopt;

    double weight_sum = 0.0;
    double wx_sum = 0.0;
    double wy_sum = 0.0;

    int bx = stats.at<int>(best_label, cv::CC_STAT_LEFT);
    int by = stats.at<int>(best_label, cv::CC_STAT_TOP);
    int bw = stats.at<int>(best_label, cv::CC_STAT_WIDTH);
    int bh = stats.at<int>(best_label, cv::CC_STAT_HEIGHT);

    for (int y = by; y < by + bh; ++y) {
        const int32_t* ptr_lbl = labels.ptr<int32_t>(y);
        const uint8_t* ptr_sal = saliency.ptr<uint8_t>(y);
        for (int x = bx; x < bx + bw; ++x) {
            if (ptr_lbl[x] == best_label) {
                double weight = ptr_sal[x];
                weight_sum += weight;
                wx_sum += x * weight;
                wy_sum += y * weight;
            }
        }
    }

    if (weight_sum < 1e-4) return std::nullopt;

    float precise_local_x = static_cast<float>(wx_sum / weight_sum);
    float precise_local_y = static_cast<float>(wy_sum / weight_sum);

    float final_x = precise_local_x + roi.x;
    float final_y = precise_local_y + roi.y;

    return cv::Point2f(final_x, final_y);
}
} // namespace crosshair::legacy_detail
