#pragma once
#include "capture.h"
#include "dxgi_capture_logic.h"
#include <memory>
#include <string>
#include <vector>

namespace win32_capture {
std::vector<dxgi_capture::OutputInfo> EnumerateOutputs(std::string& error);
std::unique_ptr<IScreenCapture> Create(const std::string& outputName, int outputSide);
}
