#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>
#include "nv12_color.h"

namespace capture {
// Immutable, owned host pixels. No CUDA work is submitted by the producer.
// A cropped view retains the original plane offsets and chroma alignment.
struct RawNv12Frame {
    std::shared_ptr<const std::vector<uint8_t>> storage;
    int width = 0, height = 0, stride = 0;
    int left = 0, top = 0, viewWidth = 0, viewHeight = 0;
    int64_t captureNs = 0;
    bool limitedRange = false; // Negotiated color; Legacy retains backend compatibility.
    Nv12ColorMatrix colorMatrix = Nv12ColorMatrix::Legacy;

    Nv12ColorSpec colorSpec() const { return {limitedRange, colorMatrix}; }

    bool empty() const {
        if (!storage || width < 2 || height < 2 || (width & 1) || (height & 1) ||
            stride < width || left < 0 || top < 0 || (left & 1) || (top & 1) ||
            viewWidth < 2 || viewHeight < 2 || (viewWidth & 1) || (viewHeight & 1) ||
            viewWidth > width || viewHeight > height || left > width-viewWidth || top > height-viewHeight)
            return true;
        const size_t rows = size_t(height) + size_t(height)/2;
        return size_t(stride) > storage->size()/rows;
    }
    RawNv12Frame centerHeight(int requested) const {
        auto out = *this;
        const int h = std::min(viewHeight, requested) & ~1;
        out.top += ((viewHeight-h)/2) & ~1;
        out.viewHeight = h;
        return out;
    }
};
}
