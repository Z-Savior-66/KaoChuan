#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <emmintrin.h>

namespace ndi {
// NDI selects the matrix from the transmitted frame dimensions, before crop.
// Fixed point SSE2 keeps this small 240 Hz conversion on the receiving thread.
struct YuvMatrix {
    int y, bu, gu, gv, rv;
    static YuvMatrix forFrame(int width, int height) {
        double kr = .299, kb = .114;
        if (width > 1920 || height > 1080) { kr = .2627; kb = .0593; }
        else if (width > 720 || height > 576) { kr = .2126; kb = .0722; }
        const double kg = 1 - kr - kb, chroma = 255. / 224.;
        const auto fixed = [](double value) { return int(std::lround(value * 8192)); };
        return {fixed(255. / 219.), fixed(chroma * 2 * (1 - kb)),
                fixed(-chroma * 2 * kb * (1 - kb) / kg),
                fixed(-chroma * 2 * kr * (1 - kr) / kg),
                fixed(chroma * 2 * (1 - kr))};
    }
};

inline uint8_t yuvByte(int value) { return uint8_t(std::clamp((value + 4096) >> 13, 0, 255)); }
inline void uyvyPixel(const uint8_t* pair, bool second, uint8_t* bgr, YuvMatrix m) {
    const int y = std::max(0, int(pair[second ? 3 : 1]) - 16) * m.y;
    const int u = int(pair[0]) - 128, v = int(pair[2]) - 128;
    bgr[0] = yuvByte(y + m.bu * u);
    bgr[1] = yuvByte(y + m.gu * u + m.gv * v);
    bgr[2] = yuvByte(y + m.rv * v);
}

inline __m128i yuvEight(__m128i y, __m128i u, __m128i v, int cy, int cu, int cv) {
    const auto weights = _mm_set1_epi32(int(uint32_t(uint16_t(cy)) | (uint32_t(uint16_t(cu)) << 16)));
    const auto vWeights = _mm_set1_epi32(uint16_t(cv));
    const auto zero = _mm_setzero_si128(), round = _mm_set1_epi32(4096);
    auto lo = _mm_madd_epi16(_mm_unpacklo_epi16(y, u), weights);
    auto hi = _mm_madd_epi16(_mm_unpackhi_epi16(y, u), weights);
    lo = _mm_add_epi32(lo, _mm_madd_epi16(_mm_unpacklo_epi16(v, zero), vWeights));
    hi = _mm_add_epi32(hi, _mm_madd_epi16(_mm_unpackhi_epi16(v, zero), vWeights));
    return _mm_packus_epi16(_mm_packs_epi32(
        _mm_srai_epi32(_mm_add_epi32(lo, round), 13),
        _mm_srai_epi32(_mm_add_epi32(hi, round), 13)), zero);
}

inline void uyvyRowToBgr(const uint8_t* row, int x, int width, uint8_t* destination, YuvMatrix m) {
    int column = 0;
    // A centered ROI may start on the second pixel of a chroma pair. Preserve
    // that exact center instead of shifting the image by one pixel.
    if (x & 1) {
        uyvyPixel(row + size_t(x - 1) * 2, true, destination, m);
        ++column;
    }
    const auto zero = _mm_setzero_si128(), mask = _mm_set1_epi16(255), bias = _mm_set1_epi16(128);
    for (; column + 8 <= width; column += 8) {
        const auto packed = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row + size_t(x + column) * 2));
        const auto y = _mm_max_epi16(_mm_sub_epi16(_mm_srli_epi16(packed, 8), _mm_set1_epi16(16)), zero);
        const auto uv = _mm_sub_epi16(_mm_and_si128(packed, mask), bias);
        const auto u = _mm_shufflehi_epi16(_mm_shufflelo_epi16(uv, _MM_SHUFFLE(2, 2, 0, 0)), _MM_SHUFFLE(2, 2, 0, 0));
        const auto v = _mm_shufflehi_epi16(_mm_shufflelo_epi16(uv, _MM_SHUFFLE(3, 3, 1, 1)), _MM_SHUFFLE(3, 3, 1, 1));
        const auto b = yuvEight(y, u, v, m.y, m.bu, 0);
        const auto g = yuvEight(y, u, v, m.y, m.gu, m.gv);
        const auto r = yuvEight(y, u, v, m.y, 0, m.rv);
        const auto bg = _mm_unpacklo_epi8(b, g), rz = _mm_unpacklo_epi8(r, zero);
        auto first = _mm_unpacklo_epi16(bg, rz), second = _mm_unpackhi_epi16(bg, rz);
        // Three-byte stores also keep the final pixel inside its destination.
        for (int n = 0; n < 4; ++n) {
            const uint32_t pixel = uint32_t(_mm_cvtsi128_si32(first));
            std::memcpy(destination + size_t(column + n) * 3, &pixel, 3);
            first = _mm_srli_si128(first, 4);
        }
        for (int n = 0; n < 4; ++n) {
            const uint32_t pixel = uint32_t(_mm_cvtsi128_si32(second));
            std::memcpy(destination + size_t(column + n + 4) * 3, &pixel, 3);
            second = _mm_srli_si128(second, 4);
        }
    }
    for (; column < width; ++column) {
        const int sourceX = x + column;
        uyvyPixel(row + size_t(sourceX & ~1) * 2, (sourceX & 1) != 0,
                  destination + size_t(column) * 3, m);
    }
}

inline bool uyvyRegionToBgr(const uint8_t* source, size_t sourceStride, int sourceWidth, int sourceHeight,
                            int x, int y, int width, int height, uint8_t* destination, size_t destinationStride) {
    if (!source || !destination || sourceWidth <= 0 || (sourceWidth & 1) || sourceHeight <= 0 ||
        x < 0 || y < 0 || width <= 0 || height <= 0 || x > sourceWidth - width || y > sourceHeight - height ||
        sourceStride < size_t(sourceWidth) * 2 || destinationStride < size_t(width) * 3) return false;
    const auto matrix = YuvMatrix::forFrame(sourceWidth, sourceHeight);
    for (int row = 0; row < height; ++row)
        uyvyRowToBgr(source + size_t(y + row) * sourceStride, x, width,
                     destination + size_t(row) * destinationStride, matrix);
    return true;
}
}
