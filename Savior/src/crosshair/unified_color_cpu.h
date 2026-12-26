#pragma once
// 旧版中心窗口找色的 CPU 对照实现，以及共用的结果类型/坐标换算。
// 当前默认准星找色使用 compact_reticle_cpu.h。

#include "crosshair/unified_color.h"

#include <cstddef>
#include <vector>

namespace crosshair
{

struct UnifiedResult
{
    bool found = false;
    int count = 0;
    int sumX = 0; // 检测画面全局坐标的整数和
    int sumY = 0;
    int seedX = 0;
    int seedY = 0;
};

// 最终坐标：两边都用这一个表达式，保证同一位模式。
inline float unifiedCentroidX(int sumX, int count)
{
    return static_cast<float>(sumX) / static_cast<float>(count);
}

inline float unifiedCentroidY(int sumY, int count)
{
    return static_cast<float>(sumY) / static_cast<float>(count);
}

namespace detail
{

// 线程私有暂存：CPU 找色可能被采集线程和推理线程同时调用。
struct UnifiedScratch
{
    std::vector<int> integral; // (w+1)*(h+1)
    std::vector<unsigned char> mask;
};

inline UnifiedScratch& unifiedScratch()
{
    static thread_local UnifiedScratch s;
    return s;
}

} // namespace detail

// 半径 r 的正方形盒和，从积分图取（越界部分自然按 0 计入）。
inline int unifiedBoxFromIntegral(const int* integral, int stride,
                                  int x0, int y0, int x1, int y1)
{
    const int a = integral[static_cast<size_t>(y0) * stride + x0];
    const int b = integral[static_cast<size_t>(y0) * stride + x1 + 1];
    const int c = integral[static_cast<size_t>(y1 + 1) * stride + x0];
    const int d = integral[static_cast<size_t>(y1 + 1) * stride + x1 + 1];
    return d - b - c + a;
}

// 完整找色。
//   bgr/step : 整幅检测画面（step 是行字节数，BGR 三通道）
//   frame_w/h: 画面尺寸
//   roi      : unifiedRoi() 的结果
//   min_pixels: 最小像素数（滑块）：既当种子窗口的色量下限，也当最终簇的门槛
inline UnifiedResult unifiedDetectCpu(const unsigned char* bgr, int step,
                                      int frame_w, int frame_h,
                                      const UnifiedRoi& roi,
                                      const UnifiedBand* bands, int band_count,
                                      int min_pixels)
{
    UnifiedResult out;
    if (!bgr || roi.w <= 0 || roi.h <= 0 || band_count <= 0)
        return out;
    if (roi.x < 0 || roi.y < 0 || roi.x + roi.w > frame_w || roi.y + roi.h > frame_h)
        return out;

    const int w = roi.w, h = roi.h;
    auto& scratch = detail::unifiedScratch();
    scratch.mask.assign(static_cast<size_t>(w) * h, 0);
    scratch.integral.assign(static_cast<size_t>(w + 1) * (h + 1), 0);

    const UnifiedBox box = unifiedBox(bands, band_count);
    const int stride = w + 1;
    int* integral = scratch.integral.data();
    unsigned char* mask = scratch.mask.data();

    // ── pass 1：掩码 + 积分图（融合成一遍）─────────────────────────────────
    int total = 0;
    for (int y = 0; y < h; ++y)
    {
        const unsigned char* src = bgr + static_cast<size_t>(roi.y + y) * step + static_cast<size_t>(roi.x) * 3;
        const int* prev = integral + static_cast<size_t>(y) * stride;
        int* cur = integral + static_cast<size_t>(y + 1) * stride;
        unsigned char* mrow = mask + static_cast<size_t>(y) * w;
        int rowsum = 0;
        for (int x = 0; x < w; ++x)
        {
            const unsigned char* p = src + static_cast<size_t>(x) * 3;
            unsigned char hit = 0;
            if (unifiedMatchBgr(bands, band_count, box, p[0], p[1], p[2]))
            {
                hit = 1;
                ++total;
            }
            mrow[x] = hit;
            rowsum += hit;
            cur[x + 1] = prev[x + 1] + rowsum;
        }
    }
    if (!total)
        return out;

    // ── pass 2：支撑门 + 复合键，选种子 ───────────────────────────────────
    const int density_r = kUnifiedDensityRadius;
    const int floor_pixels = min_pixels > 2 ? min_pixels : 2;
    const int ref_x = frame_w / 2;
    const int ref_y = frame_h / 2;

    unsigned long long best_key = 0;
    int best_lx = -1, best_ly = -1;
    for (int y = 0; y < h; ++y)
    {
        const unsigned char* mrow = mask + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x)
        {
            if (!mrow[x])
                continue;
            // 3x3 盒和 - 自身 = 8 邻域同色邻居数
            const int x0 = x > 0 ? x - 1 : 0;
            const int y0 = y > 0 ? y - 1 : 0;
            const int x1 = x + 1 < w ? x + 1 : w - 1;
            const int y1 = y + 1 < h ? y + 1 : h - 1;
            const int support = unifiedBoxFromIntegral(integral, stride, x0, y0, x1, y1) - 1;
            if (support < kUnifiedMinSupport)
                continue;

            const int dx0 = x - density_r < 0 ? 0 : x - density_r;
            const int dy0 = y - density_r < 0 ? 0 : y - density_r;
            const int dx1 = x + density_r >= w ? w - 1 : x + density_r;
            const int dy1 = y + density_r >= h ? h - 1 : y + density_r;
            const int local = unifiedBoxFromIntegral(integral, stride, dx0, dy0, dx1, dy1);
            if (local < floor_pixels)
                continue;

            const int gx = roi.x + x, gy = roi.y + y;
            const unsigned long long key = unifiedCandidateKey(gx - ref_x, gy - ref_y,
                                                               local, support, y * w + x);
            if (key > best_key)
            {
                best_key = key;
                best_lx = x;
                best_ly = y;
            }
        }
    }
    if (best_lx < 0)
        return out;

    // ── pass 3：质心（窗口锚在画面中心，边长自适应到刚好装下形状）─────────
    // 位置完全由这一步决定，与种子无关：种子只负责"这里有没有像准星的东西"。
    // 所以背景里的大色块即使抢到了种子，也拉不动报告点。
    const int ref_lx = ref_x - roi.x, ref_ly = ref_y - roi.y;
    int count = 0, sumX = 0, sumY = 0;
    if (!unifiedEnclosingWindow(mask, w, h, ref_lx, ref_ly, count, sumX, sumY))
        return out;

    if (count < floor_pixels)
        return out;

    out.found = true;
    out.count = count;
    out.sumX = sumX + roi.x * count;
    out.sumY = sumY + roi.y * count;
    out.seedX = roi.x + best_lx;
    out.seedY = roi.y + best_ly;
    return out;
}

} // namespace crosshair
