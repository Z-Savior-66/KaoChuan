#pragma once
#include "control/world_types.h"
#include "runtime/frame_context.h"
#include "mem/gpu_image.h"
#include <opencv2/core.hpp>
#include <string>

namespace depth {
enum class Phase { Stopped, Disabled, WaitingFrame, Loading, Building, Running, Error };
struct Status {
    std::string message = "2D 模式，深度推理已关闭";
    double actualFps = 0, inferenceMs = 0;
    uint64_t completed = 0;
    bool ready = false;
    bool engineReady = false;
    Phase phase = Phase::Stopped;
    double phaseSeconds = 0, resultAgeMs = -1;
};
void start();
void stop();
void configure(const control::WorldSettings& settings,const std::string& context,bool retry=false);
void submit(const cv::Mat& cpu,const GpuImage& gpu,runtime::FrameContext frame,
            const control::WorldSettings& settings,const std::string& context,bool aimActive=false);
std::shared_ptr<const control::DepthFrame> latest();
Status status();
}
