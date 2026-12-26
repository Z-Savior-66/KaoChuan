#pragma once

#include "optic_scope_state.h"
#include "optic_holo_zoom_templates.inc"
#include <opencv2/imgproc.hpp>

#include <array>
#include <vector>

namespace control {

class OpticHoloZoomReader {
public:
    OpticHoloZoomReader() {
        constexpr std::array scales{.60,.68,.76,.84,.92,1.,1.08,1.17,1.26,1.36,1.47,1.58,1.70,1.83,1.97};
        constexpr std::array aspects{.91,1.,1.10};
        for (int magnification : {1,2}) {
            const auto& bytes = magnification == 1 ? optic_holo_templates::one : optic_holo_templates::two;
            const cv::Mat padded(templateHeight + 2*padding, templateWidth + 2*padding,
                                 CV_8UC1, const_cast<unsigned char*>(bytes.data()));
            for (const double scale : scales) {
                for (const double aspect : aspects) {
                    const double horizontal = scale * aspect;
                    cv::Mat resized;
                    cv::resize(padded, resized, {}, horizontal, scale, cv::INTER_LINEAR);
                    const cv::Rect text(cvRound(padding*horizontal), cvRound(padding*scale),
                                        cvRound(templateWidth*horizontal), cvRound(templateHeight*scale));
                    templates_.push_back({magnification, scale, contrast(resized)(text).clone(),
                        part(text.size(), 32, 2, 45, 20), part(text.size(), 45, 7, 58, 20)});
                }
            }
        }
    }

    OpticZoomHint read(const cv::Mat& gray, cv::Point center) const {
        if (gray.empty() || gray.type() != CV_8UC1) return {};
        const int left = std::max(0, center.x + 12);
        const int top = std::max(0, center.y + 63);
        if (left >= gray.cols || top >= gray.rows) return {};
        const cv::Mat signal = contrast(gray(cv::Rect(left, top, gray.cols-left, gray.rows-top)));
        std::array<double, 2> best{};
        std::array<OpticZoomHint, 2> hints{};
        for (const auto& entry : templates_) {
            const int w = entry.signal.cols, h = entry.signal.rows;
            const int x0 = std::max(left, cvRound(center.x + 21*entry.scale));
            const int x1 = std::min(gray.cols, cvRound(center.x + 127*entry.scale + w));
            const int y0 = std::max(top, cvRound(center.y + 110*entry.scale));
            const int y1 = std::min(gray.rows, cvRound(center.y + 270*entry.scale + h));
            if (x1-x0 < w || y1-y0 < h) continue;
            const cv::Mat search = signal(cv::Rect(x0-left,y0-top,x1-x0,y1-y0));
            cv::Mat scores;
            cv::matchTemplate(search, entry.signal, scores, cv::TM_CCOEFF_NORMED);
            double score;
            cv::Point position;
            cv::minMaxLoc(scores, nullptr, &score, nullptr, &position);
            const int index = entry.magnification - 1;
            if (score < .54 || score <= best[index]) continue;
            const cv::Mat text = search(cv::Rect(position, entry.signal.size()));
            if (!matchesPart(text(entry.digit), entry.signal(entry.digit), .48) ||
                !matchesPart(text(entry.suffix), entry.signal(entry.suffix), .51)) continue;
            best[index] = score;
            hints[index] = {entry.magnification, x0+position.x-center.x, y0+position.y-center.y, w, h};
        }
        const int winner = best[1] > best[0] ? 1 : 0;
        return best[winner] >= .60 && best[winner]-best[1-winner] >= .07 ? hints[winner] : OpticZoomHint{};
    }

private:
    static constexpr int templateWidth = 58;
    static constexpr int templateHeight = 22;
    static constexpr int padding = 5;

    struct Template {
        int magnification;
        double scale;
        cv::Mat signal;
        cv::Rect digit;
        cv::Rect suffix;
    };

    static cv::Rect part(cv::Size size, int x0, int y0, int x1, int y1) {
        const double sx = double(size.width)/templateWidth, sy = double(size.height)/templateHeight;
        return {cv::Point(cvRound(x0*sx),cvRound(y0*sy)), cv::Point(cvRound(x1*sx),cvRound(y1*sy))};
    }

    static cv::Mat contrast(const cv::Mat& gray) {
        cv::Mat pixels, smooth;
        gray.convertTo(pixels,CV_32F);
        cv::GaussianBlur(pixels,smooth,{},1.15);
        return pixels - smooth;
    }

    static bool matchesPart(const cv::Mat& observed, const cv::Mat& reference, double threshold) {
        cv::Scalar mean, deviation;
        cv::meanStdDev(observed, mean, deviation);
        if (deviation[0] < 4.5) return false;
        cv::Mat similarity;
        cv::matchTemplate(observed, reference, similarity, cv::TM_CCOEFF_NORMED);
        return similarity.at<float>(0,0) >= threshold;
    }

    std::vector<Template> templates_;
};

} // namespace control
