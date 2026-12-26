#pragma once
#include "capture.h"
#include <memory>
#include <string>
#include <vector>
namespace wgc_capture {
struct TargetInfo { std::string id,label; };
struct Status { std::string message="WGC 未启动"; bool running=false; uint64_t frames=0; int fps=0; };
std::vector<TargetInfo> EnumerateTargets();
std::unique_ptr<IScreenCapture> Create(const std::string& target,int outputSide);
Status ReadStatus();
}
