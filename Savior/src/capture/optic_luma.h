#pragma once

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <utility>

namespace capture {

enum class OpticLumaArea {None, RightIndicator, LowerIndicator};

struct OpticLumaFrame {
    cv::Mat gray;
    int64_t capturedNs = 0;
    OpticLumaArea area = OpticLumaArea::None;
    cv::Point center;
};

// A low-rate, owned view from the original sample. The detector's frame and
// negotiated device format stay independent of this readback.
class OpticLumaTap {
public:
    void setArea(OpticLumaArea requested) {
        if (requested_.exchange(requested) == requested) return;
        std::lock_guard lock(mutex_);
        latest_ = {};
    }

    OpticLumaFrame take() {
        std::lock_guard lock(mutex_);
        return std::exchange(latest_, {});
    }

    void offer(const unsigned char* source, int width, int height, int stride,
               int channels, int64_t capturedNs) {
        const auto request = requested_.load();
        if (!source || width < 240 || height < 64 || stride == 0 ||
            (channels != 1 && channels != 2 && channels != 3 && channels != 4) ||
            request == OpticLumaArea::None) return;
        const auto rect = region(width, height, request);
        const int step = stride > 0 ? stride : -stride;
        if (rect.empty() || step < width*channels || !claim(capturedNs)) return;
        cv::Mat gray(rect.height,rect.width,CV_8UC1);
        for (int y = 0; y < rect.height; ++y) {
            const int row = rect.y+y;
            const auto* src = source + size_t(stride > 0 ? row : height-1-row)*step + rect.x*channels;
            auto* dst = gray.ptr<unsigned char>(y);
            if (channels == 1) {
                std::memcpy(dst,src,rect.width);
            } else {
                for (int x = 0; x < rect.width; ++x, src += channels) {
                    dst[x] = channels == 2 ? src[0] :
                        static_cast<unsigned char>((29*src[0] + 150*src[1] + 77*src[2] + 128) >> 8);
                }
            }
        }
        publish({std::move(gray), capturedNs, request, cv::Point(width/2,height/2) - rect.tl()});
    }

    void offer(const cv::Mat& bgr, int64_t capturedNs) {
        const auto request = requested_.load();
        if (bgr.cols < 240 || bgr.rows < 64 || bgr.type() != CV_8UC3 ||
            request == OpticLumaArea::None) return;
        const auto rect = region(bgr.cols, bgr.rows, request);
        if (rect.empty() || !claim(capturedNs)) return;
        cv::Mat gray;
        cv::cvtColor(bgr(rect),gray,cv::COLOR_BGR2GRAY);
        publish({std::move(gray), capturedNs, request, cv::Point(bgr.cols/2,bgr.rows/2) - rect.tl()});
    }

private:
    static cv::Rect region(int width, int height, OpticLumaArea area) {
        if (area == OpticLumaArea::LowerIndicator) {
            const int cx = width / 2, cy = height / 2;
            if (cy + 63 >= height) return {};
            return {cx + 12, cy + 63, std::min(cx + 360, width) - (cx + 12),
                    std::min(cy + 480, height) - (cy + 63)};
        }
        const int w = std::min(640,width);
        const int h = std::min(160,height);
        return {width/2-w/2,height/2-h/2,w,h};
    }

    bool claim(int64_t capturedNs) {
        if (capturedNs <= 0) return false;
        auto previous = reserved_.load();
        while (capturedNs - previous >= 50000000) {
            if (reserved_.compare_exchange_weak(previous,capturedNs)) return true;
        }
        return false;
    }

    void publish(OpticLumaFrame frame) {
        std::lock_guard lock(mutex_);
        if (requested_.load() == frame.area && frame.capturedNs > latest_.capturedNs) latest_ = std::move(frame);
    }

    std::atomic<OpticLumaArea> requested_{OpticLumaArea::None};
    std::atomic<int64_t> reserved_{0};
    std::mutex mutex_;
    OpticLumaFrame latest_;
};

} // namespace capture

