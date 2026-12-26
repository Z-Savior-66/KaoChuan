#pragma once

#include <cstdint>

namespace capture {
// Legacy preserves the backend's previous conversion when color metadata is absent.
enum class Nv12ColorMatrix : uint8_t { Legacy, Bt601, Bt709 };
struct Nv12ColorSpec {
    bool limitedRange = false;
    Nv12ColorMatrix matrix = Nv12ColorMatrix::Legacy;
};

// MFNominalRange: 1 = 0..255, 2 = 16..235.
// MFVideoTransferMatrix: 1 = BT.709, 2 = BT.601. Cropped dimensions cannot
// determine the input matrix. Incomplete/unsupported metadata keeps legacy rules.
inline Nv12ColorSpec nv12ColorFromMfMetadata(uint32_t range, uint32_t matrix) {
    if ((range != 1 && range != 2) || (matrix != 1 && matrix != 2)) return {};
    return {range == 2, matrix == 1 ? Nv12ColorMatrix::Bt709 : Nv12ColorMatrix::Bt601};
}

inline const char* nv12ColorName(Nv12ColorSpec color) {
    if (color.matrix == Nv12ColorMatrix::Legacy) return "legacy (color metadata unavailable/unsupported)";
    if (color.matrix == Nv12ColorMatrix::Bt709)
        return color.limitedRange ? "BT.709 limited (16..235)" : "BT.709 full (0..255)";
    return color.limitedRange ? "BT.601 limited (16..235)" : "BT.601 full (0..255)";
}

#if defined(__CUDACC__)
#define NV12_COLOR_HD __host__ __device__
#else
#define NV12_COLOR_HD
#endif
struct Nv12Bgr { uint8_t b, g, r; };
NV12_COLOR_HD inline uint8_t nv12Clip(int value) {
    return static_cast<uint8_t>(value < 0 ? 0 : value > 255 ? 255 : value);
}
NV12_COLOR_HD inline uint8_t nv12LegacyByte(float value) {
    return static_cast<uint8_t>(value < 0.f ? 0.f : value > 255.f ? 255.f : value);
}

// Shared byte quantisation for CPU preview, GPU BGR, sparse finding and fused
// tensor preprocessing. Convert/clamp each pixel BEFORE bilinear interpolation.
NV12_COLOR_HD inline Nv12Bgr nv12ToBgr(uint8_t y, uint8_t cb, uint8_t cr, Nv12ColorSpec color) {
    const int u = int(cb)-128, v = int(cr)-128;
    if (color.matrix == Nv12ColorMatrix::Legacy) {
        if (!color.limitedRange) {
            return {nv12LegacyByte(float(y)+2.03211f*float(u)),
                    nv12LegacyByte(float(y)-0.39465f*float(u)-0.58060f*float(v)),
                    nv12LegacyByte(float(y)+1.13983f*float(v))};
        }
        // Existing DirectShow conversion, retained byte-for-byte.
        const int yy = y > 16 ? int(y)-16 : 0;
        return {nv12Clip((298*yy+516*u+128)>>8), nv12Clip((298*yy-100*u-208*v+128)>>8),
                nv12Clip((298*yy+409*v+128)>>8)};
    }
    // BT.601/709 Y'CbCr equations, coefficients rounded to Q16. No transfer-
    // function/gamut enhancement: expand the signalled range and undo its matrix.
    const bool bt709 = color.matrix == Nv12ColorMatrix::Bt709;
    const int yy = color.limitedRange ? (y > 16 ? int(y)-16 : 0) : int(y);
    const int base = (color.limitedRange ? 76309 : 65536)*yy + 32768;
    const int rv = color.limitedRange ? (bt709 ? 117489 : 104597) : (bt709 ? 103206 : 91881);
    const int gu = color.limitedRange ? (bt709 ? -13975 : -25675) : (bt709 ? -12276 : -22553);
    const int gv = color.limitedRange ? (bt709 ? -34925 : -53279) : (bt709 ? -30679 : -46802);
    const int bu = color.limitedRange ? (bt709 ? 138438 : 132201) : (bt709 ? 121609 : 116130);
    return {nv12Clip((base+bu*u)>>16), nv12Clip((base+gu*u+gv*v)>>16), nv12Clip((base+rv*v)>>16)};
}
#undef NV12_COLOR_HD
}
