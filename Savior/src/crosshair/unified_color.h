#pragma once
// CPU / GPU 共用的整数 HSV、颜色档和 ROI 几何。当前默认准星的
// 形状判据在 compact_reticle.h；下方的距离档/密度键和中心窗口保留给
// 旧算法回归对照，不参与默认找色。找色与目标消费同一帧，输出仍是检测图坐标。
// 画面中心只用于候选排序；开镜圆点可以相对中心移动。这里不涉及鼠标计数。

#include <cstddef>
#include <cstdint>

#ifdef __CUDACC__
#define XHAIR_HD __host__ __device__
#else
#define XHAIR_HD
#endif

namespace crosshair
{

// 一次最多消费这么多条颜色档（GPU 路径的固定预算）。
inline constexpr int kUnifiedMaxBands = 16;

// ── 编译期常数（刻意不做旋钮：调它们等于换算法，需要重新实测）────────────
// 8 邻域里至少要有这么多同色邻居才算"有效像素"（单点色噪出局；1px 细笔画的
// 中间像素恰好有 2 个邻居，所以细十字/细环/细方框都留得住）。
inline constexpr int kUnifiedMinSupport = 2;
// 选点用的局部色量窗口半径（11x11）。
inline constexpr int kUnifiedDensityRadius = 5;
// 低画质容限：颜色档勾了"精确HSV"就不放宽，不勾则 S/V 下限各放宽这么多。
inline constexpr int kUnifiedRelax = 30;
// 距离量化步长（px）：距离先按这个粒度分档，同一档内再由色量定胜负。
inline constexpr int kUnifiedDistanceQuantum = 2;
// ROI 上限（与 GPU 缓冲预算一致）。
inline constexpr int kUnifiedMaxRoiSide = 512;

// 一条颜色档。relax != 0 表示启用"低画质容限"（S/V 下限放宽 kUnifiedRelax）。
// h_low > h_high 表示跨 0 环绕（红档常见），两条通路都必须按环绕解释。
struct UnifiedBand
{
    int h_low, h_high;
    int s_min, s_max;
    int v_min, v_max;
    int relax;
};

struct UnifiedRoi
{
    int x, y, w, h;
};

// ── 整数 HSV ────────────────────────────────────────────────────────────────
// H 取 0..179（OpenCV 8 位口径），S/V 取 0..255。
// 与 am_centroid.h 的标量口径同源但不逐位相同：这里刻意用纯整数，好让 CPU 和
// GPU 的边界行为完全一致（旧 CPU 走 OpenCV cvtColor、旧 GPU 走 float 公式，
// 同一个像素的 H 能差 1）。
XHAIR_HD inline void unifiedHsv(int b, int g, int r, int& h, int& s, int& v)
{
    const int hi = r > g ? (r > b ? r : b) : (g > b ? g : b);
    const int lo = r < g ? (r < b ? r : b) : (g < b ? g : b);
    const int delta = hi - lo;
    v = hi;
    s = hi ? (delta * 255) / hi : 0;
    h = 0;
    if (!s || !delta)
        return;
    // 最大通道的判定顺序 (r, g, b) 是算法的一部分：并列时必须与 GPU 同序。
    if (hi == r)
    {
        const int base = (30 * (g - b)) / delta;
        h = base < 0 ? base + 180 : base;
    }
    else if (hi == g)
    {
        h = (30 * (b - r)) / delta + 60;
    }
    else
    {
        h = (30 * (r - g)) / delta + 120;
    }
}

XHAIR_HD inline int unifiedSFloor(const UnifiedBand& band)
{
    if (!band.relax)
        return band.s_min;
    return band.s_min > kUnifiedRelax ? band.s_min - kUnifiedRelax : 0;
}

XHAIR_HD inline int unifiedVFloor(const UnifiedBand& band)
{
    if (!band.relax)
        return band.v_min;
    return band.v_min > kUnifiedRelax ? band.v_min - kUnifiedRelax : 0;
}

// 一条档 + 一个已算好的 HSV 是否命中。环绕区间按环绕解释。
XHAIR_HD inline bool unifiedMatch(const UnifiedBand& band, int h, int s, int v)
{
    if (v < unifiedVFloor(band) || v > band.v_max)
        return false;
    if (s < unifiedSFloor(band) || s > band.s_max)
        return false;
    if (band.h_low <= band.h_high)
        return h >= band.h_low && h <= band.h_high;
    return h >= band.h_low || h <= band.h_high; // 跨 0 环绕
}

// 所有颜色档的并集包围盒（每帧算一次，不要放进像素循环）。
struct UnifiedBox
{
    int v_lo, v_hi, s_lo;
};

XHAIR_HD inline UnifiedBox unifiedBox(const UnifiedBand* bands, int band_count)
{
    UnifiedBox box{ 255, 0, 255 };
    for (int i = 0; i < band_count; ++i)
    {
        const int vf = unifiedVFloor(bands[i]);
        const int sf = unifiedSFloor(bands[i]);
        if (vf < box.v_lo) box.v_lo = vf;
        if (bands[i].v_max > box.v_hi) box.v_hi = bands[i].v_max;
        if (sf < box.s_lo) box.s_lo = sf;
    }
    return box;
}

// 多档判定：先过一个廉价的包围盒再算 HSV。
// V 只要 max(b,g,r)（三通道比较），S 只要一次整数交叉相乘（免除法）；
// 背景像素绝大多数在这里就被拒了，H 那步（最贵）根本不用算 ——
// 这是大 ROI 下最重要的一处省法。
//
// 交叉相乘形式的 S 下限判定不会误杀：真命中要求 s_trunc >= s_lo，而
// s_real >= s_trunc，于是 delta*255 >= s_lo*v 必然成立，快速否决不会触发。
XHAIR_HD inline bool unifiedMatchBgr(const UnifiedBand* bands, int band_count,
                                     const UnifiedBox& box, int b, int g, int r)
{
    if (band_count <= 0)
        return false;
    const int v = r > g ? (r > b ? r : b) : (g > b ? g : b);
    const int lo = r < g ? (r < b ? r : b) : (g < b ? g : b);
    if (v < box.v_lo || v > box.v_hi)
        return false;
    const int delta = v - lo;
    if (v > 0 && delta * 255 < box.s_lo * v)
        return false;

    int h, s, vv;
    unifiedHsv(b, g, r, h, s, vv);
    for (int i = 0; i < band_count; ++i)
        if (unifiedMatch(bands[i], h, s, vv))
            return true;
    return false;
}

// ── ROI 几何 ───────────────────────────────────────────────────────────────
// 与 crosshair_detector.cpp 的 dynamic_center_roi 和 crosshair_runtime.cpp 的
// 内联版本完全一致：水平居中，垂直方向底边落在画面中心下方 10px（再叠加
// 用户偏移）。两个驱动都走这里，避免"同一个配置两边锚定不同"。
XHAIR_HD inline UnifiedRoi unifiedRoi(int frame_w, int frame_h,
                                      int rect_w, int rect_h, int offset_y)
{
    UnifiedRoi roi{};
    int w = rect_w < 4 ? 4 : rect_w;
    int h = rect_h < 4 ? 4 : rect_h;
    if (w > frame_w) w = frame_w;
    if (h > frame_h) h = frame_h;
    if (w > kUnifiedMaxRoiSide) w = kUnifiedMaxRoiSide;
    if (h > kUnifiedMaxRoiSide) h = kUnifiedMaxRoiSide;
    if (frame_w < 4 || frame_h < 4)
        return roi;
    int x = frame_w / 2 - w / 2;
    int y = frame_h / 2 - h + 10 + offset_y;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x > frame_w - w) x = frame_w - w;
    if (y > frame_h - h) y = frame_h - h;
    roi.x = x; roi.y = y; roi.w = w; roi.h = h;
    return roi;
}

// The user ROI stays the seed area for small dots. Structured optical marks
// can extend below its historical +10px bottom edge, so algorithm 0 includes
// a small centered shape window when the default-sized ROI is in use.
XHAIR_HD inline UnifiedRoi reticleRoi(int frame_w, int frame_h,
                                      int rect_w, int rect_h, int offset_y, bool fullRange = false)
{
    UnifiedRoi roi = unifiedRoi(frame_w, frame_h, rect_w, rect_h, offset_y);
    if (fullRange) {
        if (roi.w <= 0 || roi.h <= 0) return roi;
        // Read context for shape checks; candidate centers remain in the
        // configured rectangle, including its formerly excluded boundary.
        const int spareX=(kUnifiedMaxRoiSide-roi.w)/2,spareY=(kUnifiedMaxRoiSide-roi.h)/2;
        const int padX=spareX<22?spareX:22,padY=spareY<22?spareY:22;
        const int left=roi.x<padX?0:roi.x-padX,top=roi.y<padY?0:roi.y-padY;
        const int right=roi.x+roi.w+padX>frame_w?frame_w:roi.x+roi.w+padX;
        const int bottom=roi.y+roi.h+padY>frame_h?frame_h:roi.y+roi.h+padY;
        return {left,top,right-left,bottom-top};
    }
    if (roi.w <= 0 || roi.h <= 0 || rect_w < 40 || rect_h < 40) return roi;
    const int x0 = frame_w / 2 - 28, x1 = frame_w / 2 + 28;
    const int y0 = frame_h / 2 - 28, y1 = frame_h / 2 + 28;
    const int left = roi.x < x0 ? roi.x : (x0 < 0 ? 0 : x0);
    const int top = roi.y < y0 ? roi.y : (y0 < 0 ? 0 : y0);
    const int right = roi.x + roi.w > x1 ? roi.x + roi.w : (x1 > frame_w ? frame_w : x1);
    const int bottom = roi.y + roi.h > y1 ? roi.y + roi.h : (y1 > frame_h ? frame_h : y1);
    if (right - left <= kUnifiedMaxRoiSide && bottom - top <= kUnifiedMaxRoiSide)
        roi = {left, top, right - left, bottom - top};
    return roi;
}

// ── 候选键 ─────────────────────────────────────────────────────────────────
// 位布局（高位优先，越大越优）：
//   [63..36] 距离档：到参考点的切比雪夫距离按 kUnifiedDistanceQuantum 分档取反
//   [35..28] 局部色量：窗口内命中像素数（封顶 255）
//   [27..24] 支撑度：8 邻域同色邻居数（封顶 15）
//   [23..0]  索引取反：并列时取扫描顺序里更靠前的那一个（与遍历顺序无关）
// 参考点用画面中心 ⇒ 主先验是"离准星位置最近"，色量只在同一距离档内定胜负。
// 这样背景里的大色块（红墙、火光、血条）再也压不过准星。
XHAIR_HD inline unsigned long long unifiedCandidateKey(int dx, int dy,
                                                       int local_count,
                                                       int support, int index)
{
    int d = dx < 0 ? -dx : dx;
    const int ay = dy < 0 ? -dy : dy;
    if (ay > d) d = ay; // 切比雪夫距离
    int bucket = 255 - d / kUnifiedDistanceQuantum;
    if (bucket < 0) bucket = 0;
    if (local_count > 255) local_count = 255;
    if (support > 15) support = 15;
    const unsigned long long inv = static_cast<unsigned long long>(0xFFFFFFu - (static_cast<unsigned>(index) & 0xFFFFFFu));
    return (static_cast<unsigned long long>(bucket) << 36)
         | (static_cast<unsigned long long>(local_count) << 28)
         | (static_cast<unsigned long long>(support) << 24)
         | inv;
}

// ── 参考实现（顺序版，供测试与 CPU 小 ROI 直接使用）────────────────────────
// 8 邻域同色邻居数（不含自身）。越界的邻居按"非命中"处理：ROI 边界上的像素
// 天然更难通过支撑门，这正是我们想要的（贴边的背景色块会被压掉）。
XHAIR_HD inline int unifiedNeighborSupport(const unsigned char* mask,
                                           int w, int h, int lx, int ly)
{
    int support = 0;
    for (int dy = -1; dy <= 1; ++dy)
    {
        const int yy = ly + dy;
        if (yy < 0 || yy >= h)
            continue;
        for (int dx = -1; dx <= 1; ++dx)
        {
            if (!dx && !dy)
                continue;
            const int xx = lx + dx;
            if (xx < 0 || xx >= w)
                continue;
            if (mask[yy * w + xx])
                ++support;
        }
    }
    return support;
}

// 半径 r 的正方形窗口内命中像素数（含自身）。
XHAIR_HD inline int unifiedBoxSum(const unsigned char* mask, int w, int h,
                                  int lx, int ly, int r)
{
    const int x0 = lx - r < 0 ? 0 : lx - r;
    const int y0 = ly - r < 0 ? 0 : ly - r;
    const int x1 = lx + r >= w ? w - 1 : lx + r;
    const int y1 = ly + r >= h ? h - 1 : ly + r;
    int sum = 0;
    for (int y = y0; y <= y1; ++y)
    {
        const unsigned char* row = mask + static_cast<size_t>(y) * w;
        for (int x = x0; x <= x1; ++x)
            sum += row[x] != 0;
    }
    return sum;
}

// ── 质心窗口（CPU 与 GPU 都调这一份，逐位一致）─────────────────────────────
// 设计：窗口**锚在参考点（画面中心）不动**，只自适应边长——从小到大逐级试，
// 直到"再加一圈基本不再多出命中像素"为止，也就是形状被装进去了。
//
// 为什么不用均值漂移（把窗口反复重新居中）：实测它会从准星"爬"到旁边更大的
// 色块上（20x20 红块放在左侧 30px 时，报告点偏 15.5px）。锚死窗口后这种迁移
// 从结构上不可能发生，而且：
//   * 空心准星（细环/棱镜/十字）——窗口长大到把整个形状装下，质心就是几何中心；
//   * 旁边的大色块——只要它落在"装下形状所需的最小窗口"之外就完全偏不动结果；
//   * 满屏同色背景——窗口长到上限为止，质心≈参考点本身，天然无害；
//   * 没有准星时最坏也只是贴着画面中心，不会出现天外飞点。


// 返回是否"装下了形状"（false = 窗口长到上限还在长，说明这片颜色比任何合理
// 准星都大 → 调用方按 miss 处理，比报一个被背景拽歪的点安全），并经引用给出
// 最终窗口的整数和。
inline constexpr int kUnifiedCentroidR0 = 4;
inline constexpr int kUnifiedCentroidMaxR = 24;

XHAIR_HD inline void unifiedWindowStats(const unsigned char* mask, int w, int h,
                                        int cx, int cy, int r,
                                        int& count, int& sumX, int& sumY)
{
    const int x0 = cx - r < 0 ? 0 : cx - r;
    const int y0 = cy - r < 0 ? 0 : cy - r;
    const int x1 = cx + r >= w ? w - 1 : cx + r;
    const int y1 = cy + r >= h ? h - 1 : cy + r;
    count = 0; sumX = 0; sumY = 0;
    for (int y = y0; y <= y1; ++y)
    {
        const unsigned char* row = mask + static_cast<size_t>(y) * w;
        for (int x = x0; x <= x1; ++x)
        {
            if (!row[x])
                continue;
            ++count;
            sumX += x;
            sumY += y;
        }
    }
}

XHAIR_HD inline bool unifiedEnclosingWindow(const unsigned char* mask, int w, int h,
                                            int cx, int cy,
                                            int& count, int& sumX, int& sumY)
{
    static const int kLadder[6] = { 4, 6, 8, 12, 16, 24 };
    int prev_count = 0, prev_sumX = 0, prev_sumY = 0;
    int cur_count = 0, cur_sumX = 0, cur_sumY = 0;
    unifiedWindowStats(mask, w, h, cx, cy, kLadder[0], prev_count, prev_sumX, prev_sumY);
    for (int i = 1; i < 6; ++i)
    {
        const int r = kLadder[i] > kUnifiedCentroidMaxR ? kUnifiedCentroidMaxR : kLadder[i];
        unifiedWindowStats(mask, w, h, cx, cy, r, cur_count, cur_sumX, cur_sumY);
        if (cur_count <= prev_count + prev_count / 4 + 2)
        {
            count = prev_count; sumX = prev_sumX; sumY = prev_sumY;
            return true; // 形状已经装进去了
        }
        prev_count = cur_count; prev_sumX = cur_sumX; prev_sumY = cur_sumY;
    }
    count = prev_count; sumX = prev_sumX; sumY = prev_sumY;
    return false; // 一路长到上限：这片颜色太大，不是准星
}

} // namespace crosshair

#undef XHAIR_HD
