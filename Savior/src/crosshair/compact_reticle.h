#pragma once

#include "unified_color.h"

#ifdef __CUDACC__
#define RETICLE_HD __host__ __device__
#else
#define RETICLE_HD
#endif

namespace crosshair {

struct ReticleCandidate {
    unsigned long long key = 0;
    int count = 0, sumX = 0, sumY = 0;
};

RETICLE_HD inline bool reticleCandidateInRoi(const ReticleCandidate& c,
    int rx, int ry, const UnifiedRoi& roi)
{
    if (!c.key || c.count <= 0) return false;
    const long long x = c.sumX + static_cast<long long>(rx)*c.count;
    const long long y = c.sumY + static_cast<long long>(ry)*c.count;
    return x >= static_cast<long long>(roi.x)*c.count &&
        x < static_cast<long long>(roi.x+roi.w)*c.count &&
        y >= static_cast<long long>(roi.y)*c.count &&
        y < static_cast<long long>(roi.y+roi.h)*c.count;
}

RETICLE_HD inline int reticlePixelQuality(int b, int g, int r)
{
    const int hi = b > g ? (b > r ? b : r) : (g > r ? g : r);
    const int lo = b < g ? (b < r ? b : r) : (g < r ? g : r);
    return hi + (hi - lo); // Brightness plus chroma; all integer on both backends.
}

RETICLE_HD inline int reticleQuality(const unsigned char* bgr, int step, int x, int y)
{
    const auto* p = bgr + static_cast<size_t>(y) * step + static_cast<size_t>(x) * 3;
    return reticlePixelQuality(p[0], p[1], p[2]);
}

RETICLE_HD inline int reticleQualityAt(const unsigned char* bgr, int step, int rx, int ry,
    int roiW, int x, int y, const unsigned short* cachedQuality)
{
    return cachedQuality ? cachedQuality[y * roiW + x] : reticleQuality(bgr, step, rx + x, ry + y);
}

RETICLE_HD inline bool reticleCorePixel(const unsigned char* mask, int w, int h,
    const unsigned char* bgr, int step, int rx, int ry, int x, int y, int threshold,
    const unsigned short* cachedQuality)
{
    return x >= 0 && y >= 0 && x < w && y < h && (mask[y * w + x] & 8) &&
        reticleQualityAt(bgr, step, rx, ry, w, x, y, cachedQuality) >= threshold;
}

RETICLE_HD inline bool reticleNeutralPixel(const unsigned char* bgr, int step, int x, int y)
{
    const auto* p = bgr + static_cast<size_t>(y) * step + static_cast<size_t>(x) * 3;
    const int hi = p[0] > p[1] ? (p[0] > p[2] ? p[0] : p[2]) : (p[1] > p[2] ? p[1] : p[2]);
    const int lo = p[0] < p[1] ? (p[0] < p[2] ? p[0] : p[2]) : (p[1] < p[2] ? p[1] : p[2]);
    return hi >= 160 && hi - lo <= 45;
}

// The default classifier uses this veto. A clear white hip-fire cross means
// a nearby colored scene speck is not the requested optical reticle. Large bright
// walls/discs fail the low-corner-density test and do not trigger the veto.
RETICLE_HD inline bool reticleHipCrossPresent(const unsigned char* bgr, int step,
    int width, int height, int cx, int cy)
{
    if (cx < 5 || cy < 5 || cx + 5 >= width || cy + 5 >= height) return false;
    int total = 0;
    for (int arm = 0; arm < 4; ++arm) {
        int count = 0, outer = 0;
        for (int d = 3; d <= 5; ++d) for (int t = -1; t <= 1; ++t) {
            const int x = cx + (arm < 2 ? (arm == 0 ? -d : d) : t);
            const int y = cy + (arm < 2 ? t : (arm == 2 ? -d : d));
            if (reticleNeutralPixel(bgr, step, x, y)) { ++count; if (d >= 4) ++outer; }
        }
        if (count < 2 || outer == 0) return false;
        total += count;
    }
    int corners = 0;
    for (int sy = -1; sy <= 1; sy += 2) for (int sx = -1; sx <= 1; sx += 2)
        for (int y = 2; y <= 4; ++y) for (int x = 2; x <= 4; ++x)
            corners += reticleNeutralPixel(bgr, step, cx + sx * x, cy + sy * y);
    return corners * 2 < total;
}

// Same bounded, frame-local classifier for scalar CPU and CUDA threads.
// A dot needs a bright compact core; color alone never establishes a hit.
RETICLE_HD inline ReticleCandidate compactReticleCandidate(
    const unsigned char* mask, int w, int h, const unsigned char* bgr, int step,
    int rx, int ry, int x, int y, int referenceX, int referenceY, int minPixels,
    bool relaxed = false, const unsigned short* cachedQuality = nullptr, bool fullRange = false)
{
    ReticleCandidate out;
    if (!(mask[y * w + x] & 8)) return out;
    const int radius = relaxed ? 6 : 4;
    int allowedX = rx + w / 2 - referenceX;
    if (allowedX < 0) allowedX = -allowedX;
    allowedX = allowedX > 12 ? allowedX + 2 : 12;
    int allowedY = ry + h / 2 - referenceY;
    if (allowedY < 0) allowedY = -allowedY;
    allowedY = allowedY > 12 ? allowedY + 2 : 12;
    int seedDx = rx + x - referenceX, seedDy = ry + y - referenceY;
    if (seedDx < 0) seedDx = -seedDx;
    if (seedDy < 0) seedDy = -seedDy;
    // The centroid cannot move farther than radius from this seed. Cull only
    // seeds whose entire core window cannot reach the existing acceptance
    // area, before the expensive neighborhood/shape work (CPU and CUDA).
    if (!fullRange && (seedDx > allowedX + radius || seedDy > allowedY + radius)) return out;
    const int seedQuality = reticleQualityAt(bgr, step, rx, ry, w, x, y, cachedQuality);
    int surround = 0, samples = 0;
    for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
        if (!dx && !dy) continue;
        const int xx = x + dx * 5, yy = y + dy * 5;
        if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue;
        surround += reticleQualityAt(bgr, step, rx, ry, w, xx, yy, cachedQuality);
        ++samples;
    }
    if (samples < 4) return out;
    surround /= samples;
    if (seedQuality < surround + 24) return out;
    const int threshold = seedQuality - 96 > surround + 24 ? seedQuality - 96 : surround + 24;
    const int side = radius * 2 + 1;

    int left = w, top = h, right = -1, bottom = -1, quality = 0;
    int sumXX = 0, sumYY = 0, sumXY = 0;
    unsigned long long coreBits[3] = {0, 0, 0};
    for (int dy = -radius; dy <= radius; ++dy) for (int dx = -radius; dx <= radius; ++dx) {
        const int xx = x + dx, yy = y + dy;
        if (!reticleCorePixel(mask, w, h, bgr, step, rx, ry, xx, yy, threshold, cachedQuality)) continue;
        int support = 0;
        for (int ny = -1; ny <= 1; ++ny) for (int nx = -1; nx <= 1; ++nx) {
            if (!nx && !ny) continue;
            support += reticleCorePixel(mask, w, h, bgr, step, rx, ry,
                                        xx + nx, yy + ny, threshold, cachedQuality);
        }
        if (support < (relaxed ? 2 : 3)) continue; // The wider path recovers compressed dot arcs.
        const int bit = (dy + radius) * side + dx + radius;
        coreBits[bit / 64] |= 1ull << (bit % 64);
        ++out.count; out.sumX += xx; out.sumY += yy;
        sumXX += dx * dx; sumYY += dy * dy; sumXY += dx * dy;
        quality += reticleQualityAt(bgr, step, rx, ry, w, xx, yy, cachedQuality);
        if (xx < left) left = xx; if (xx > right) right = xx;
        if (yy < top) top = yy; if (yy > bottom) bottom = yy;
    }
    const int floor = minPixels > 4 ? minPixels : 4;
    if (out.count < floor) return ReticleCandidate{};
    // An unbounded blob/line cannot become a dot just because our window cut it.
    if (left <= x - radius || right >= x + radius || top <= y - radius || bottom >= y + radius ||
        left == 0 || top == 0 || right == w - 1 || bottom == h - 1) return ReticleCandidate{};
    const int bw = right - left + 1, bh = bottom - top + 1;
    if (bw < 2 || bh < 2 || bw > 2 * bh || bh > 2 * bw ||
        out.count * 100 < bw * bh * (relaxed ? 35 : 50))
        return ReticleCandidate{};
    // Only a thick colour region connected to this core can establish a
    // splash. The old neighbourhood-wide veto also collected separate scene
    // pixels and one-pixel optic/laser strokes, rejecting otherwise valid dots.
    // Flood bounded row bitsets shared by CPU/CUDA; a 2x2 support requirement
    // keeps thin strokes out while retaining dim, broad spark tails.
    int rawLeft = left, rawRight = right, rawTop = top, rawBottom = bottom;
    const int rawRadius = radius + 2, rawSide = 2 * rawRadius + 1;
    unsigned int eligible[17] = {}, connected[17] = {};
    for (int ly = 0; ly < rawSide; ++ly) for (int lx = 0; lx < rawSide; ++lx) {
        const int xx = x - rawRadius + lx, yy = y - rawRadius + ly;
        if (xx < 1 || yy < 1 || xx+1 >= w || yy+1 >= h || !(mask[yy*w+xx]&1)) continue;
        bool thick = false;
        for (int sy = -1; sy <= 1; sy += 2) for (int sx = -1; sx <= 1; sx += 2)
            thick |= (mask[yy*w+xx+sx]&1) && (mask[(yy+sy)*w+xx]&1) && (mask[(yy+sy)*w+xx+sx]&1);
        if (thick) eligible[ly] |= 1u << lx;
        if (lx >= 2 && ly >= 2 && lx < side+2 && ly < side+2) {
            const int bit = (ly-2)*side + lx-2;
            if ((coreBits[bit/64] >> (bit%64)) & 1ull) connected[ly] |= 1u << lx;
        }
    }
    for (int iteration = 0; iteration < rawSide * rawSide; ++iteration) {
        bool changed = false;
        for (int ly = 0; ly < rawSide; ++ly) {
            unsigned int near = connected[ly];
            if (ly) near |= connected[ly-1];
            if (ly+1 < rawSide) near |= connected[ly+1];
            const unsigned int next = connected[ly] | (eligible[ly] & (near | (near<<1) | (near>>1)));
            changed |= next != connected[ly]; connected[ly] = next;
        }
        if (!changed) break;
    }
    for (int ly = 0; ly < rawSide; ++ly) for (int lx = 0; lx < rawSide; ++lx) {
        if (connected[ly] & (1u << lx)) {
            const int xx = x - rawRadius + lx, yy = y - rawRadius + ly;
            if (xx < rawLeft) rawLeft = xx; if (xx > rawRight) rawRight = xx;
            if (yy < rawTop) rawTop = yy; if (yy > rawBottom) rawBottom = yy;
        }
    }
    const int rawW = rawRight-rawLeft+1, rawH = rawBottom-rawTop+1;
    if (rawW > bw+4 || rawH > bh+4 || rawW > 2*rawH || rawH > 2*rawW)
        return ReticleCandidate{};
    // Compressed green dots can have neutral holes. Require diagonal coverage
    // instead of filling those holes or broadening the user's HSV bands.
    unsigned int quadrants = 0;
    for (int i = 0; i < side * side; ++i) {
        const bool hit = ((coreBits[i / 64] >> (i % 64)) & 1ull) != 0;
        if (!hit) continue;
        const int dx = 2 * (x + i % side - radius) - left - right;
        const int dy = 2 * (y + i / side - radius) - top - bottom;
        if (dx && dy) quadrants |= 1u << ((dx > 0 ? 1 : 0) + (dy > 0 ? 2 : 0));
    }
    int covered = 0;
    for (int i = 0; i < 4; ++i) covered += (quadrants >> i) & 1u;
    if (covered < 3) return ReticleCandidate{}; // Thin crosses have no diagonal coverage.

    const long long sx = out.sumX - x * out.count, sy = out.sumY - y * out.count;
    const long long ax = static_cast<long long>(out.count) * sumXX - sx * sx;
    const long long ay = static_cast<long long>(out.count) * sumYY - sy * sy;
    const long long xy = static_cast<long long>(out.count) * sumXY - sx * sy;
    const long long determinant = ax * ay - xy * xy, trace = ax + ay;
    if (ax <= 0 || ay <= 0 || determinant * 100 < trace * trace * (relaxed ? 5 : 8))
        return ReticleCandidate{}; // Diagonal streaks fail even with a square bbox.
    int contrast = quality / out.count - surround;
    if (contrast < 24) return ReticleCandidate{};
    if (contrast > 255) contrast = 255;
    int distanceX = (out.sumX + rx * out.count) / out.count - referenceX;
    int distanceY = (out.sumY + ry * out.count) / out.count - referenceY;
    if (distanceX < 0) distanceX = -distanceX;
    if (distanceY < 0) distanceY = -distanceY;
    if (!fullRange && (distanceX > allowedX || distanceY > allowedY)) return ReticleCandidate{};
    int distance = distanceX > distanceY ? distanceX : distanceY;
    if (distance > 64) distance = 64;
    const int fill = out.count * 255 / (bw * bh);
    const int balance = static_cast<int>(determinant * 1020 / (trace * trace));
    const int score = 2000 + contrast * 2 + fill / 2 + balance / 2 - distance * 24;
    out.key = (relaxed ? (1ull << 62) : (1ull << 63)) |
        (static_cast<unsigned long long>(score) << 32) |
        (0xffffffffu - static_cast<unsigned int>(y * w + x));
    return out;
}

// An unlit etched reticle is selected explicitly with the Black preset. Its
// pixels must be darker than their immediate surroundings, not merely dark:
// otherwise a dark target or a scope housing would fill the mask.
RETICLE_HD inline bool reticleDarkBand(const UnifiedBand& band)
{
    return band.h_low == 0 && band.h_high == 179 && band.s_min == 0 &&
        band.s_max == 255 && band.v_min == 0 && band.v_max <= 100;
}

RETICLE_HD inline bool reticleDarkEnabled(const UnifiedBand* bands, int count)
{
    for (int i = 0; i < count; ++i) if (reticleDarkBand(bands[i])) return true;
    return false;
}

RETICLE_HD inline bool reticleWhiteBand(const UnifiedBand& band)
{
    return band.h_low == 0 && band.h_high == 179 &&
        band.s_max <= 45 && band.v_min >= 180;
}

RETICLE_HD inline bool reticleWhiteEnabled(const UnifiedBand* bands, int count)
{
    for (int i = 0; i < count; ++i)
        if (reticleWhiteBand(bands[i])) return true;
    return false;
}

RETICLE_HD inline UnifiedBox reticleColorBox(const UnifiedBand* bands, int count)
{
    UnifiedBox box{255, 0, 255};
    for (int i = 0; i < count; ++i) {
        if (reticleDarkBand(bands[i]) || reticleWhiteBand(bands[i])) continue;
        const int vf = unifiedVFloor(bands[i]), sf = unifiedSFloor(bands[i]);
        if (vf < box.v_lo) box.v_lo = vf;
        if (bands[i].v_max > box.v_hi) box.v_hi = bands[i].v_max;
        if (sf < box.s_lo) box.s_lo = sf;
    }
    return box;
}

RETICLE_HD inline bool reticleColorMatchBgr(const UnifiedBand* bands, int count,
    const UnifiedBox& box, int b, int g, int r)
{
    const int hi = r > g ? (r > b ? r : b) : (g > b ? g : b);
    const int lo = r < g ? (r < b ? r : b) : (g < b ? g : b);
    if (hi < box.v_lo || hi > box.v_hi || (hi && (hi - lo) * 255 < box.s_lo * hi)) return false;
    int h, s, v;
    unifiedHsv(b, g, r, h, s, v);
    for (int i = 0; i < count; ++i)
        if (!reticleDarkBand(bands[i]) && !reticleWhiteBand(bands[i]) &&
            unifiedMatch(bands[i], h, s, v)) return true;
    return false;
}

// Thin projected lines often lose saturation after compression. This mask is
// used only by the symmetric long-line fallback; it never seeds a small dot.
RETICLE_HD inline bool reticleSoftColorMatchBgr(const UnifiedBand* bands, int count,
    int b, int g, int r)
{
    const int hi = r > g ? (r > b ? r : b) : (g > b ? g : b);
    if (hi < 70) return false;
    int h, s, v;
    unifiedHsv(b, g, r, h, s, v);
    for (int i = 0; i < count; ++i) {
        const auto& band = bands[i];
        if (reticleDarkBand(band) || band.s_max <= 45) continue;
        const int sFloor = band.s_min / 4 > 20 ? band.s_min / 4 : 20;
        const int vFloor = band.v_min > 120 ? band.v_min - 50 : 70;
        if (s < sFloor || s > band.s_max || v < vFloor || v > band.v_max) continue;
        if (band.h_low <= band.h_high ? (h >= band.h_low && h <= band.h_high) :
            (h >= band.h_low || h <= band.h_high)) return true;
    }
    return false;
}

RETICLE_HD inline bool reticleSoftInTrackingArea(int x, int y, int width, int height, bool fullRange = false)
{
    if (fullRange) return x>=0 && y>=0 && x<width && y<height;
    const int dx = x - width / 2, dy = y - height / 2;
    return dx >= -22 && dx <= 22 && dy >= -22 && dy <= 22;
}

RETICLE_HD inline bool reticleDarkStroke(const unsigned char* bgr, int step,
    int width, int height, int x, int y)
{
    if (x < 4 || y < 4 || x + 4 >= width || y + 4 >= height) return false;
    const auto* p = bgr + static_cast<size_t>(y) * step + static_cast<size_t>(x) * 3;
    const int v = p[0] > p[1] ? (p[0] > p[2] ? p[0] : p[2]) : (p[1] > p[2] ? p[1] : p[2]);
    if (v > 100) return false;
    int surround = 0;
    for (int dy = -4; dy <= 4; dy += 8) for (int dx = -4; dx <= 4; dx += 8) {
        const auto* q = bgr + static_cast<size_t>(y + dy) * step + static_cast<size_t>(x + dx) * 3;
        const int hi = q[0] > q[1] ? (q[0] > q[2] ? q[0] : q[2]) : (q[1] > q[2] ? q[1] : q[2]);
        surround += hi;
    }
    return surround >= 4 * (v + 38);
}

RETICLE_HD inline bool reticleDarkInTrackingArea(int x, int y, int width, int height, bool fullRange = false)
{
    if (fullRange) return x>=0 && y>=0 && x<width && y<height;
    const int dx = x - width / 2, dy = y - height / 2;
    return dx >= -12 && dx <= 12 && dy >= -12 && dy <= 12;
}

// Keep the dot core inside the configured seed rectangle; the wider shape
// window must not turn background marks below the user's ROI into new dots.
RETICLE_HD inline bool reticleDotSeedArea(int x, int y, const UnifiedRoi& roi)
{
    const int margin = roi.w >= 32 && roi.h >= 32 ? 4 : 1;
    return x >= roi.x + margin && y >= roi.y + margin &&
        x < roi.x + roi.w - margin && y < roi.y + roi.h - margin;
}

RETICLE_HD inline bool reticleSearchContains(int x, int y, const UnifiedRoi& roi)
{
    return x >= roi.x && y >= roi.y && x < roi.x+roi.w && y < roi.y+roi.h;
}

RETICLE_HD inline bool reticleShapeHit(const unsigned char* mask, int w, int h,
    int x, int y, unsigned char channel)
{
    return x >= 0 && y >= 0 && x < w && y < h && (mask[y * w + x] & channel) != 0;
}

RETICLE_HD inline bool reticleShapeNear(const unsigned char* mask, int w, int h,
    int x, int y, unsigned char channel)
{
    for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx)
        if (reticleShapeHit(mask, w, h, x + dx, y + dy, channel)) return true;
    return false;
}

// Fallback for symmetric line/circle reticles. Each CUDA thread and CPU
// center uses this exact integer test. The result reports the geometric center
// rather than the centroid of the strokes (which shifts on partial rings).
RETICLE_HD inline ReticleCandidate shapedReticleCandidate(
    const unsigned char* mask, int w, int h, int rx, int ry, int x, int y,
    int referenceX, int referenceY, int minPixels, unsigned char channel,
    bool teeOnly = false, bool fullRange = false)
{
    ReticleCandidate out;
    if (channel == 4) {
        if (x < 18 || y < 18 || x + 18 >= w || y + 18 >= h) return out;
        int dx = rx + x - referenceX, dy = ry + y - referenceY;
        if (dx < 0) dx = -dx; if (dy < 0) dy = -dy;
        int distance = dx > dy ? dx : dy;
        if (!fullRange && distance > 5) return out;
        if (fullRange && distance > 32) distance = 32;
        int arms[4] = {0,0,0,0};
        for (int d = 6; d <= 16; ++d) for (int arm = 0; arm < 4; ++arm) {
            bool found = false;
            for (int t = -1; t <= 1; ++t) {
                const int xx = x + (arm < 2 ? (arm == 0 ? -d : d) : t);
                const int yy = y + (arm < 2 ? t : (arm == 2 ? -d : d));
                found |= reticleShapeHit(mask,w,h,xx,yy,channel);
            }
            arms[arm] += found;
        }
        if (arms[0] < 5 || arms[1] < 3 || arms[2] < 6 || arms[3] < 4) return out;
        int density = 0;
        for (int yy = -18; yy <= 18; ++yy) for (int xx = -18; xx <= 18; ++xx)
            density += reticleShapeHit(mask,w,h,x+xx,y+yy,channel);
        if (density > 100) return out;
        out.count = arms[0] + arms[1] + arms[2] + arms[3];
        if (out.count < minPixels) return ReticleCandidate{};
        out.sumX = x * out.count; out.sumY = y * out.count;
        const int score = 1800 + out.count * 12 - distance * 45;
        out.key = (1ull << 61) | (static_cast<unsigned long long>(score) << 32) |
            (0xffffffffu - static_cast<unsigned int>(y * w + x));
        return out;
    }
    if (x < 9 || y < 9 || x + 9 >= w || y + 9 >= h) return out;
    int dx = rx + x - referenceX, dy = ry + y - referenceY;
    if (dx < 0) dx = -dx; if (dy < 0) dy = -dy;
    int distance = dx > dy ? dx : dy;
    if (!fullRange && distance > (channel == 2 ? 4 : 10)) return out;
    if (fullRange && distance > 32) distance = 32;

    int arms[4] = {0, 0, 0, 0};
    for (int d = 2; d <= 7; ++d) {
        for (int arm = 0; arm < 4; ++arm) {
            bool found = false;
            for (int t = -1; t <= 1; ++t) {
                const int xx = x + (arm < 2 ? (arm == 0 ? -d : d) : t);
                const int yy = y + (arm < 2 ? t : (arm == 2 ? -d : d));
                found |= reticleShapeHit(mask, w, h, xx, yy, channel);
            }
            arms[arm] += found;
        }
    }
    int diagonal = 0;
    for (int sy = -1; sy <= 1; sy += 2) for (int sx = -1; sx <= 1; sx += 2)
        for (int d = 3; d <= 6; ++d)
            diagonal += reticleShapeHit(mask, w, h, x + sx * d, y + sy * d, channel);
    const int armFloor = channel == 2 ? 6 : 4;
    bool cross = arms[0] >= armFloor && arms[1] >= armFloor &&
        arms[2] >= armFloor && arms[3] >= armFloor &&
        diagonal <= 5;
    if (cross) {
        int total = arms[0] + arms[1] + arms[2] + arms[3];
        if (total < minPixels) cross = false;
        const int hdiff = arms[0] - arms[1], vdiff = arms[2] - arms[3];
        if (hdiff > 2 || hdiff < -2 || vdiff > 2 || vdiff < -2) cross = false;
    }
    const int hdiff = arms[0] - arms[1];
    bool tee = !cross && channel == 1 && arms[0] >= 5 && arms[1] >= 5 &&
        hdiff <= 1 && hdiff >= -1 &&
        ((arms[2] >= 5 && arms[3] <= 2) || (arms[3] >= 5 && arms[2] <= 2));
    if (tee) {
        int localDensity = 0;
        for (int yy = -6; yy <= 6; ++yy) for (int xx = -6; xx <= 6; ++xx)
            localDensity += reticleShapeHit(mask,w,h,x+xx,y+yy,channel);
        if (localDensity > 64) tee = false;
    }
    if (teeOnly) {
        if (tee) {
            out.count = arms[0] + arms[1] + arms[2] + arms[3];
            if (out.count < minPixels) return ReticleCandidate{};
            out.sumX = x * out.count; out.sumY = y * out.count;
            const int score = 4300 + out.count * 8 - distance * 40;
            out.key = (1ull << 63) | (1ull << 59) |
                (static_cast<unsigned long long>(score) << 32) |
                (0xffffffffu - static_cast<unsigned int>(y * w + x));
            return out;
        }
        if (channel != 1) return out;
    }

    bool ring = false;
    int ringScore = 0, ringPixels = 0;
    if (!teeOnly && !cross && !tee && channel == 1) for (int radius = 3; radius <= 7; ++radius) {
        const int q = (radius * 7 + 5) / 10;
        int sectors = 0;
        sectors += reticleShapeNear(mask,w,h,x-radius,y,channel);
        sectors += reticleShapeNear(mask,w,h,x+radius,y,channel);
        sectors += reticleShapeNear(mask,w,h,x,y-radius,channel);
        sectors += reticleShapeNear(mask,w,h,x,y+radius,channel);
        for (int sy = -1; sy <= 1; sy += 2) for (int sx = -1; sx <= 1; sx += 2)
            sectors += reticleShapeNear(mask,w,h,x+sx*q,y+sy*q,channel);
        int core = 0;
        for (int yy = -1; yy <= 1; ++yy) for (int xx = -1; xx <= 1; ++xx)
            core += reticleShapeHit(mask,w,h,x+xx,y+yy,channel);
        if (sectors >= 8 && core <= 1 && (fullRange || distance <= 6)) {
            const int inner = (radius - 1) * (radius - 1);
            const int outer = (radius + 1) * (radius + 1);
            int pixels = 0;
            for (int yy = -radius - 1; yy <= radius + 1; ++yy)
                for (int xx = -radius - 1; xx <= radius + 1; ++xx) {
                    const int d2 = xx * xx + yy * yy;
                    if (d2 >= inner && d2 <= outer)
                        pixels += reticleShapeHit(mask, w, h, x + xx, y + yy, channel);
                }
            if (pixels > ringPixels) { ring = true; ringScore = sectors; ringPixels = pixels; }
        }
    }
    int chevronArms = 0;
    if (!cross && !tee && !ring && channel == 1 && reticleShapeHit(mask,w,h,x,y,channel)) {
        int apexWidth = 0;
        for (int t = -3; t <= 3; ++t)
            apexWidth += reticleShapeHit(mask,w,h,x+t,y,channel);
        if (apexWidth <= 5) {
            const int numerators[3] = {1, 3, 1}, denominators[3] = {1, 4, 2};
            for (int direction = -1; direction <= 1; direction += 2)
                for (int slope = 0; slope < 3; ++slope) {
                    int leftHits = 0, rightHits = 0, oppositeHits = 0, interior = 0;
                    for (int d = 2; d <= 8; ++d) {
                        const int rise = (d * numerators[slope] + denominators[slope] / 2) /
                                         denominators[slope];
                        leftHits += reticleShapeNear(mask,w,h,x-d,y+direction*rise,channel);
                        rightHits += reticleShapeNear(mask,w,h,x+d,y+direction*rise,channel);
                        oppositeHits += reticleShapeNear(mask,w,h,x-d,y-direction*rise,channel);
                        oppositeHits += reticleShapeNear(mask,w,h,x+d,y-direction*rise,channel);
                        if (d >= 3) for (int t = 2 - d; t <= d - 2; ++t)
                            interior += reticleShapeHit(mask,w,h,x+t,y+direction*rise,channel);
                    }
                    if (leftHits >= 5 && rightHits >= 5 && oppositeHits <= 4 && interior <= 44 &&
                        leftHits + rightHits > chevronArms)
                        chevronArms = leftHits + rightHits;
                }
        }
    }
    const bool strongChevron = chevronArms >= 13 && (fullRange || distance <= 4);
    if (teeOnly && !strongChevron) return out;
    if (!cross && !tee && !ring && !chevronArms) return out;
    out.count = cross ? arms[0] + arms[1] + arms[2] + arms[3] :
        tee ? arms[0] + arms[1] + arms[2] + arms[3] :
        ring ? ringPixels : chevronArms;
    if (out.count < minPixels) return ReticleCandidate{};
    out.sumX = x * out.count; out.sumY = y * out.count;
    const int score = (tee ? 4300 + out.count * 8 :
        strongChevron ? 4200 + chevronArms * 12 :
        cross ? 1700 + out.count * 8 :
        ring ? 1500 + ringScore * 12 + out.count * 24 :
               1550 + chevronArms * 16) - distance * 40;
    out.key = (tee ? ((1ull << 63) | (1ull << 59)) :
        strongChevron ? ((1ull << 63) | (1ull << 56)) : (1ull << 61)) |
        (static_cast<unsigned long long>(score) << 32) |
        (0xffffffffu - static_cast<unsigned int>(y * w + x));
    return out;
}

// Larger optical circles are often hollow or interrupted at the bottom. Their
// paired sides and upper arc establish a center even when a bright edge pixel
// looks locally like a dot. This high-confidence geometry can outrank a dot.
RETICLE_HD inline ReticleCandidate largeRingCandidate(
    const unsigned char* mask, int w, int h, int x, int y,
    int rx, int ry, int referenceX, int referenceY, int minPixels,
    unsigned char channel, bool fullRange = false)
{
    ReticleCandidate out;
    if (channel == 2 || x < 21 || y < 21 || x + 21 >= w || y + 21 >= h) return out;
    int dx = rx + x - referenceX, dy = ry + y - referenceY;
    if (dx < 0) dx = -dx; if (dy < 0) dy = -dy;
    int distance = dx > dy ? dx : dy;
    if (!fullRange && distance > 4) return out;
    if (fullRange && distance > 64) distance = 64;
    int core = 0;
    for (int yy = -1; yy <= 1; ++yy) for (int xx = -1; xx <= 1; ++xx)
        core += reticleShapeHit(mask, w, h, x + xx, y + yy, channel);
    if (core > 2) return out;

    int bestPixels = 0, bestSectors = 0;
    for (int radius = 8; radius <= 18; ++radius) {
        const int q = (radius * 7 + 5) / 10;
        const bool left = reticleShapeNear(mask,w,h,x-radius,y,channel);
        const bool right = reticleShapeNear(mask,w,h,x+radius,y,channel);
        const bool top = reticleShapeNear(mask,w,h,x,y-radius,channel);
        if (!left || !right || !top) continue;
        int sectors = 3 + reticleShapeNear(mask,w,h,x,y+radius,channel);
        for (int sy = -1; sy <= 1; sy += 2) for (int sx = -1; sx <= 1; sx += 2)
            sectors += reticleShapeNear(mask,w,h,x+sx*q,y+sy*q,channel);
        if (sectors < 6) continue;
        const int inner = (radius - 2) * (radius - 2);
        const int outer = (radius + 2) * (radius + 2);
        int pixels = 0, interior = 0;
        const int interiorLimit = (radius - 4) * (radius - 4);
        for (int yy = -radius - 2; yy <= radius + 2; ++yy)
            for (int xx = -radius - 2; xx <= radius + 2; ++xx) {
                const int d2 = xx * xx + yy * yy;
                if (d2 >= inner && d2 <= outer)
                    pixels += reticleShapeHit(mask,w,h,x+xx,y+yy,channel);
                if (d2 <= interiorLimit)
                    interior += reticleShapeHit(mask,w,h,x+xx,y+yy,channel);
            }
        int floor = radius * 2 > minPixels ? radius * 2 : minPixels;
        if (floor < 32) floor = 32;
        if (pixels < floor) continue;
        if (interior * 4 > pixels) continue; // A filled target/body is not an optical ring.
        if (sectors > bestSectors || (sectors == bestSectors && pixels > bestPixels)) {
            bestSectors = sectors; bestPixels = pixels;
        }
    }
    if (!bestPixels) return out;
    out.count = bestPixels; out.sumX = x * bestPixels; out.sumY = y * bestPixels;
    const int score = 5000 + bestSectors * 40 + bestPixels * 4 - distance * 60;
    out.key = (1ull << 63) | (1ull << 60) |
        (static_cast<unsigned long long>(score) << 32) |
        (0xffffffffu - static_cast<unsigned int>(y * w + x));
    return out;
}

// White thermal optics put long, separated guide lines around the target.
// Three straight, thin arms locate their intersection without interpreting
// the bright subject in the center as the reticle itself.
RETICLE_HD inline ReticleCandidate longWhiteReticleCandidate(
    const unsigned char* bgr, int step, int frameW, int frameH,
    int roiX, int roiY, int roiW, int x, int y,
    int referenceX, int referenceY, int minPixels, bool fullRange = false)
{
    ReticleCandidate out;
    const int cx = roiX + x, cy = roiY + y;
    int dx = cx - referenceX, dy = cy - referenceY;
    if (dx < 0) dx = -dx; if (dy < 0) dy = -dy;
    int distance = dx > dy ? dx : dy;
    if ((!fullRange && distance > 3) || cx < 65 || cy < 65 || cx + 65 >= frameW || cy + 65 >= frameH)
        return out;
    if (fullRange && distance > 64) distance = 64;
    int arms[3] = {0,0,0}, offAxis = 0;
    for (int d = 25; d <= 60; ++d) for (int arm = 0; arm < 3; ++arm) {
        bool found = false;
        for (int t = -1; t <= 1; ++t) {
            const int xx = cx + (arm == 0 ? -d : arm == 1 ? d : t);
            const int yy = cy + (arm < 2 ? t : -d);
            found |= reticleNeutralPixel(bgr,step,xx,yy);
        }
        arms[arm] += found;
        const int xx = cx + (arm == 0 ? -d : arm == 1 ? d : 5);
        const int yy = cy + (arm < 2 ? 5 : -d);
        offAxis += reticleNeutralPixel(bgr,step,xx,yy);
    }
    if (arms[0] < 24 || arms[1] < 24 || arms[2] < 24 || offAxis > 20)
        return out;
    out.count = arms[0] + arms[1] + arms[2];
    if (out.count < minPixels) return ReticleCandidate{};
    out.sumX = x * out.count; out.sumY = y * out.count;
    const int score = 6000 + out.count * 4 - distance * 80;
    out.key = (1ull << 63) | (1ull << 60) | (1ull << 58) |
        (static_cast<unsigned long long>(score) << 32) |
        (0xffffffffu - static_cast<unsigned int>(y * roiW + x));
    return out;
}

RETICLE_HD inline bool reticleDarkLinePixel(const unsigned char* bgr, int step,
    int x, int y, bool horizontal)
{
    const auto* p = bgr + static_cast<size_t>(y) * step + static_cast<size_t>(x) * 3;
    const int v = p[0] > p[1] ? (p[0] > p[2] ? p[0] : p[2]) : (p[1] > p[2] ? p[1] : p[2]);
    if (v > 60) return false;
    const int x1 = horizontal ? x : x - 7, x2 = horizontal ? x : x + 7;
    const int y1 = horizontal ? y - 7 : y, y2 = horizontal ? y + 7 : y;
    const auto* a = bgr + static_cast<size_t>(y1) * step + static_cast<size_t>(x1) * 3;
    const auto* b = bgr + static_cast<size_t>(y2) * step + static_cast<size_t>(x2) * 3;
    const int va = a[0] > a[1] ? (a[0] > a[2] ? a[0] : a[2]) : (a[1] > a[2] ? a[1] : a[2]);
    const int vb = b[0] > b[1] ? (b[0] > b[2] ? b[0] : b[2]) : (b[1] > b[2] ? b[1] : b[2]);
    return va + vb >= 2 * (v + 10);
}

RETICLE_HD inline ReticleCandidate longBlackReticleCandidate(
    const unsigned char* bgr, int step, int frameW, int frameH,
    int roiX, int roiY, int roiW, int x, int y,
    int referenceX, int referenceY, int minPixels, bool fullRange = false)
{
    ReticleCandidate out;
    const int cx = roiX + x, cy = roiY + y;
    int dx = cx - referenceX, dy = cy - referenceY;
    if (dx < 0) dx = -dx; if (dy < 0) dy = -dy;
    int distance = dx > dy ? dx : dy;
    if ((!fullRange && distance > 3) || cx < 110 || cy < 110 || cx + 110 >= frameW || cy + 110 >= frameH)
        return out;
    if (fullRange && distance > 64) distance = 64;
    int arms[3] = {0,0,0};
    for (int d = 45; d <= 100; ++d) for (int arm = 0; arm < 3; ++arm) {
        bool found = false;
        for (int t = -1; t <= 1; ++t) {
            const int xx = cx + (arm == 0 ? -d : arm == 1 ? d : t);
            const int yy = cy + (arm < 2 ? t : d);
            found |= reticleDarkLinePixel(bgr,step,xx,yy,arm < 2);
        }
        arms[arm] += found;
    }
    if (arms[0] < 40 || arms[1] < 40 || arms[2] < 40) return out;
    out.count = arms[0] + arms[1] + arms[2];
    if (out.count < minPixels) return ReticleCandidate{};
    out.sumX = x * out.count; out.sumY = y * out.count;
    const int score = 5800 + out.count * 4 - distance * 80;
    out.key = (1ull << 63) | (1ull << 60) | (1ull << 57) |
        (static_cast<unsigned long long>(score) << 32) |
        (0xffffffffu - static_cast<unsigned int>(y * roiW + x));
    return out;
}

} // namespace crosshair

#undef RETICLE_HD
