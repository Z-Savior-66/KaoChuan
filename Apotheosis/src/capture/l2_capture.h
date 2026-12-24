#pragma once

#include "capture.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace l2_capture
{

struct AdapterInfo
{
    std::string deviceName;   // \Device\NPF_{GUID}
    std::string friendlyName;
    std::string description;
    std::string mac;          // XX-XX-XX-XX-XX-XX
    std::string ipv4;
    bool linkUp = false;
    uint64_t linkSpeedBps = 0;
    std::string label;        // Display text for UI dropdown
};

std::vector<AdapterInfo> EnumerateAdapters(std::string& error);

std::unique_ptr<IScreenCapture> Create(const std::string& deviceName,
                                       int outputSide,
                                       int outputHeight,
                                       bool gpuDecode);

} // namespace l2_capture
