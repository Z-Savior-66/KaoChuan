#pragma once

namespace capture {
struct OutputRegion {
    int left, top, width, height;
    bool matches(int outputWidth, int outputHeight) const {
        return width == outputWidth && height == outputHeight;
    }
};

// Even origins preserve the existing NV12/YUY2 chroma alignment.
inline OutputRegion outputRegion(int sourceWidth, int sourceHeight,
                                 int outputWidth, int outputHeight, bool crop) {
    if (crop && sourceWidth >= outputWidth && sourceHeight >= outputHeight)
        return {((sourceWidth-outputWidth)/2)&~1, ((sourceHeight-outputHeight)/2)&~1,
                outputWidth, outputHeight};
    return {0, 0, sourceWidth, sourceHeight};
}
}
