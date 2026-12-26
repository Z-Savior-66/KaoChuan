#pragma once

#include "capture.h"
#include "capture_card_caps.h"

namespace hws_capture {

std::vector<MFDeviceInfo> EnumerateDevices(std::string& error);
std::unique_ptr<IScreenCapture> Create(const std::string& key, const std::string& format,
                                       int width, int height, int fps, int outputSide);

}
