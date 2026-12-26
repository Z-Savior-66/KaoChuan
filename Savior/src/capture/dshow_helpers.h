#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace dshow::detail
{

struct CapabilityCandidate
{
    int index = -1;
    int64_t minInterval = 0;
    int64_t maxInterval = 0;
    int64_t nominalInterval = 0;
    bool isVideoInfo = true;
};

struct SelectedCapability
{
    int index = -1;
    int64_t interval = 0;
    bool coversTargetFps = false;
    int64_t intervalError = 0;
    bool isVideoInfo = true;
};

inline std::vector<SelectedCapability> SelectCapabilityCandidates(
    const std::vector<CapabilityCandidate>& candidates,
    int targetFps)
{
    std::vector<SelectedCapability> ordered;
    ordered.reserve(candidates.size());

    const int64_t targetInterval = targetFps > 0
        ? static_cast<int64_t>(std::llround(10000000.0 / targetFps))
        : 0;

    for (const auto& c : candidates)
    {
        int64_t chosen = c.nominalInterval > 0 ? c.nominalInterval : targetInterval;
        if (targetInterval > 0)
        {
            if (c.minInterval > 0 && c.maxInterval >= c.minInterval)
                chosen = std::clamp(targetInterval, c.minInterval, c.maxInterval);
            else if (c.minInterval > 0 && targetInterval < c.minInterval)
                chosen = c.minInterval;
            else if (c.maxInterval > 0 && targetInterval > c.maxInterval)
                chosen = c.maxInterval;
            else if (c.nominalInterval > 0)
                chosen = c.nominalInterval;
            else
                chosen = targetInterval;
        }

        bool covers = true;
        int64_t error = 0;
        if (targetFps > 0 && chosen > 0)
        {
            const int64_t diff = std::llabs(chosen - targetInterval);
            const int chosenFps = static_cast<int>(std::lround(10000000.0 / chosen));
            const int64_t tol = std::max<int64_t>(1, targetInterval / 50); // 2% tolerance
            covers = (std::abs(chosenFps - targetFps) <= 1) || (diff <= tol);
            error = diff;
        }
        else if (targetFps > 0)
        {
            covers = false;
            error = INT64_MAX;
        }

        ordered.push_back(SelectedCapability{
            c.index,
            chosen,
            covers,
            error,
            c.isVideoInfo
        });
    }

    std::sort(ordered.begin(), ordered.end(), [](const SelectedCapability& a, const SelectedCapability& b) {
        if (a.coversTargetFps != b.coversTargetFps)
            return a.coversTargetFps > b.coversTargetFps;
        if (a.intervalError != b.intervalError)
            return a.intervalError < b.intervalError;
        if (a.isVideoInfo != b.isVideoInfo)
            return a.isVideoInfo > b.isVideoInfo;
        return a.index < b.index;
    });

    return ordered;
}

enum class RawFormat
{
    Unknown,
    Nv12,
    Yuy2,
    Rgb24,
    Rgb32,
    Mjpg
};

struct RawCropLayout
{
    RawFormat format = RawFormat::Unknown;
    int width = 0;
    int height = 0;
    int stride = 0;
    int channels = 0;
    int crop = 0;
    int left = 0;
    int top = 0;
    bool bottomUp = false;
    size_t packedBytes = 0;
};

inline RawCropLayout MakeRawCropLayout(
    RawFormat format,
    int width,
    int height,
    int stride,
    int side,
    bool bottomUp)
{
    RawCropLayout layout;
    layout.format = format;
    layout.width = width;
    layout.height = height;
    layout.stride = stride;

    if (width <= 0 || height <= 0 || side <= 0)
        return layout;

    switch (format)
    {
    case RawFormat::Nv12:
        layout.channels = 1;
        layout.crop = std::min({width, height, side}) & ~1;
        layout.left = ((width - layout.crop) / 2) & ~1;
        layout.top = ((height - layout.crop) / 2) & ~1;
        layout.bottomUp = false;
        if (layout.crop >= 2)
            layout.packedBytes = static_cast<size_t>(layout.crop) * (layout.crop + layout.crop / 2);
        else
            layout.crop = 0;
        break;
    case RawFormat::Yuy2:
        layout.channels = 2;
        layout.crop = std::min({width, height, side}) & ~1;
        layout.left = ((width - layout.crop) / 2) & ~1;
        layout.top = (height - layout.crop) / 2;
        layout.bottomUp = false;
        if (layout.crop >= 2)
            layout.packedBytes = static_cast<size_t>(layout.crop) * layout.crop * 2;
        else
            layout.crop = 0;
        break;
    case RawFormat::Rgb24:
        layout.channels = 3;
        layout.crop = std::min({width, height, side});
        layout.left = (width - layout.crop) / 2;
        layout.top = (height - layout.crop) / 2;
        layout.bottomUp = bottomUp;
        if (layout.crop > 0)
            layout.packedBytes = static_cast<size_t>(layout.crop) * layout.crop * 3;
        break;
    case RawFormat::Rgb32:
        layout.channels = 4;
        layout.crop = std::min({width, height, side});
        layout.left = (width - layout.crop) / 2;
        layout.top = (height - layout.crop) / 2;
        layout.bottomUp = bottomUp;
        if (layout.crop > 0)
            layout.packedBytes = static_cast<size_t>(layout.crop) * layout.crop * 4;
        break;
    case RawFormat::Mjpg:
    case RawFormat::Unknown:
    default:
        layout.crop = 0;
        layout.packedBytes = 0;
        break;
    }

    return layout;
}

inline bool CopyRawCenterRoi(
    const RawCropLayout& layout,
    const uint8_t* src,
    size_t srcBytes,
    std::vector<uint8_t>& dst)
{
    if (!src || layout.crop <= 0 || layout.width <= 0 || layout.height <= 0 || layout.channels <= 0)
        return false;
    if (layout.stride < layout.width * layout.channels)
        return false;
    if (layout.left < 0 || layout.top < 0
        || layout.left + layout.crop > layout.width
        || layout.top + layout.crop > layout.height)
        return false;

    const size_t stride = static_cast<size_t>(layout.stride);
    if (layout.format == RawFormat::Nv12)
    {
        if (layout.crop < 2 || (layout.crop & 1) || (layout.left & 1) || (layout.top & 1) || (layout.height & 1))
            return false;
        const size_t required = stride * (static_cast<size_t>(layout.height) + layout.height / 2);
        if (srcBytes < required)
            return false;
        dst.resize(layout.packedBytes);
        for (int row = 0; row < layout.crop; ++row)
        {
            std::memcpy(dst.data() + static_cast<size_t>(row) * layout.crop,
                        src + static_cast<size_t>(layout.top + row) * stride + layout.left,
                        static_cast<size_t>(layout.crop));
        }
        const size_t uvBase = static_cast<size_t>(layout.height) * stride;
        for (int row = 0; row < layout.crop / 2; ++row)
        {
            std::memcpy(dst.data() + static_cast<size_t>(layout.crop + row) * layout.crop,
                        src + uvBase + static_cast<size_t>(layout.top / 2 + row) * stride + layout.left,
                        static_cast<size_t>(layout.crop));
        }
        return true;
    }

    if (layout.format != RawFormat::Yuy2
        && layout.format != RawFormat::Rgb24
        && layout.format != RawFormat::Rgb32)
        return false;

    const size_t rowPayload = static_cast<size_t>(layout.width) * layout.channels;
    const size_t minRequired = static_cast<size_t>(layout.height - 1) * stride + rowPayload;
    if (srcBytes < minRequired)
        return false;

    const size_t cropRowBytes = static_cast<size_t>(layout.crop) * layout.channels;
    const size_t leftBytes = static_cast<size_t>(layout.left) * layout.channels;
    dst.resize(layout.packedBytes);

    for (int row = 0; row < layout.crop; ++row)
    {
        const int srcRow = layout.bottomUp
            ? (layout.height - 1 - (layout.top + row))
            : (layout.top + row);
        std::memcpy(dst.data() + static_cast<size_t>(row) * cropRowBytes,
                    src + static_cast<size_t>(srcRow) * stride + leftBytes,
                    cropRowBytes);
    }
    return true;
}

class FramePacer
{
public:
    void reset() noexcept { nextDueNs_ = 0; }

    bool allow(int targetFps, int sourceFps, int64_t nowNs) noexcept
    {
        if (targetFps <= 0 || sourceFps <= targetFps + std::max(2, targetFps / 100))
        {
            nextDueNs_ = 0;
            return true;
        }
        const int64_t intervalNs = static_cast<int64_t>(std::llround(1000000000.0 / targetFps));
        if (intervalNs <= 0)
        {
            nextDueNs_ = 0;
            return true;
        }
        const int64_t toleranceNs = std::min<int64_t>(500000, intervalNs / 16);
        if (nextDueNs_ == 0)
        {
            nextDueNs_ = nowNs + intervalNs;
            return true;
        }
        if (nowNs + toleranceNs < nextDueNs_)
            return false;
        nextDueNs_ += intervalNs;
        if (nextDueNs_ < nowNs - intervalNs)
            nextDueNs_ = nowNs + intervalNs;
        return true;
    }

private:
    int64_t nextDueNs_ = 0;
};

} // namespace dshow::detail
