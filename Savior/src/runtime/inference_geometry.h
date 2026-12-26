#pragma once

#include <algorithm>
#include <cmath>

namespace runtime {
struct ImageSize { int width, height; };

// The setting names the width. Round the 3/4 height up to a full YOLO stride;
// capture and inference use the same real pixels (416x320, 320x256).
inline ImageSize detectionSize(int side, bool adaptive) {
    side = std::clamp(side, 32, 2048);
    return {side, adaptive ? (side * 3 / 4 + 31) / 32 * 32 : side};
}
inline ImageSize alignedModelSize(ImageSize crop) {
    // Also covers unusual model widths that are not a full stride.
    return {(crop.width + 31) / 32 * 32, (crop.height + 31) / 32 * 32};
}

// Shared by GPU packing and detection decoding, including fixed square engines.
struct InputMapping {
    int width = 0, height = 0, left = 0, top = 0;
    float scaleX = 1, scaleY = 1;
    float sourceX(float x) const { return (x-left)*scaleX; }
    float sourceY(float y) const { return (y-top)*scaleY; }
};
inline InputMapping inputMapping(int sourceWidth, int sourceHeight,
                                 int modelWidth, int modelHeight, bool letterbox) {
    InputMapping m;
    m.width = std::max(1, modelWidth); m.height = std::max(1, modelHeight);
    sourceWidth = std::max(1, sourceWidth); sourceHeight = std::max(1, sourceHeight);
    if (letterbox) {
        const double scale = std::min(double(m.width)/sourceWidth, double(m.height)/sourceHeight);
        m.width = std::clamp(int(std::lround(sourceWidth*scale)), 1, modelWidth);
        m.height = std::clamp(int(std::lround(sourceHeight*scale)), 1, modelHeight);
        m.left = (modelWidth-m.width)/2; m.top = (modelHeight-m.height)/2;
    }
    m.scaleX = float(sourceWidth)/m.width; m.scaleY = float(sourceHeight)/m.height;
    return m;
}
}
