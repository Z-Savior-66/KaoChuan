#ifndef CROSSHAIR_RUNTIME_H
#define CROSSHAIR_RUNTIME_H

#include <atomic>
#include <chrono>
#include <mutex>

#include <opencv2/opencv.hpp>

#include "crosshair_detector.h"
#include "runtime/frame_crosshair.h"
#include "capture/raw_nv12_frame.h"

class GpuImage;

namespace crosshair_runtime
{

struct PivotSnapshot
{
    double x = 0.0;
    double y = 0.0;
    std::chrono::steady_clock::time_point ts{};
    bool valid = false;
    int active_hotkey = -1;
    // 镭射找色的完整拟合结果（枪口→激光点），只给预览画线用；瞄点仍然只看
    // x/y（可能经过端点平滑）。crosshair 路径不会填这些字段。
    bool laser_valid = false;
    cv::Point2f laser_muzzle{};
    cv::Point2f laser_tip{};
    cv::Point2f laser_visible_tip{};
    int width=0,height=0;
};

inline constexpr int kFreshnessMs = 20;

PivotSnapshot read();
PivotSnapshot publish(PivotSnapshot snap);

PivotSnapshot read_static_ref();
void publish_static_ref(const PivotSnapshot& ref);

PivotSnapshot process_frame(const cv::Mat& bgrFrame, int64_t captured_ns = 0,
                            bool crosshair_only = false);

// All four algorithms run on the retained inference image,
// whether that image resides on the GPU or CPU.
bool same_frame_crosshair_active();
bool cpu_path_active();
PivotSnapshot process_gpu_frame(const GpuImage& bgrFrame);

bool capture_frequency_active();
bool capture_search_due();
void reset_frame_search();
void process_capture_frame(const cv::Mat& cpu, const GpuImage& gpu, runtime::FrameContext frame);
runtime::FrameCrosshair for_inference_frame(const cv::Mat& cpu, const GpuImage& gpu,
                                          runtime::FrameContext frame);
runtime::FrameCrosshair for_inference_frame_isolated(const cv::Mat& cpu, const GpuImage& gpu,
                                                   runtime::FrameContext frame);
runtime::FrameCrosshair for_inference_nv12(const GpuImage& packed,
    const capture::RawNv12Frame& layout, runtime::FrameContext frame, bool isolated);

}

#endif // CROSSHAIR_RUNTIME_H
