#include "crosshair/compact_reticle_cpu.h"
#include "crosshair/color_picker.h"
#include <cmath>
#include <cstdio>
#include <vector>

using namespace crosshair;
namespace {
int failures = 0;
void check(bool ok, const char* name) { if (!ok) { ++failures; std::printf("FAIL: %s\n", name); } }
const UnifiedBand green{40, 85, 100, 255, 100, 255, 1};
const UnifiedBand red{0, 10, 120, 255, 120, 255, 1};
const UnifiedBand black{0, 179, 0, 255, 0, 100, 0};
const UnifiedBand white{0, 179, 0, 35, 200, 255, 1};
struct Scene {
    int w, h, step;
    std::vector<unsigned char> data;
    Scene(int width = 80, int height = 80)
        : w(width), h(height), step(width * 3 + 7), data(static_cast<size_t>(step) * h, 0) {}
    void pixel(int x, int y, int b = 0, int g = 255, int r = 0) {
        auto* p = data.data() + y * step + x * 3; p[0] = b; p[1] = g; p[2] = r;
    }
    void rect(int x, int y, int width, int height) {
        for (int yy = y; yy < y + height; ++yy) for (int xx = x; xx < x + width; ++xx) pixel(xx, yy);
    }
};
UnifiedResult detect(const Scene& s, int minPixels = 4, const UnifiedBand& band = green) {
    return compactReticleDetectCpu(s.data.data(), s.step, s.w, s.h,
        reticleRoi(s.w, s.h, 40, 40, 0), &band, 1, minPixels,
        unifiedRoi(s.w, s.h, 40, 40, 0));
}
// Device-style order-independent max-key reduction, with integer results only.
UnifiedResult deviceStyle(const Scene& s, const UnifiedBand& band = green) {
    if (reticleHipCrossPresent(s.data.data(), s.step, s.w, s.h, s.w / 2, s.h / 2)) return {};
    const auto roi = reticleRoi(s.w, s.h, 40, 40, 0);
    const auto dotRoi = unifiedRoi(s.w, s.h, 40, 40, 0);
    std::vector<unsigned char> mask(roi.w * roi.h);
    const auto box = reticleColorBox(&band, 1);
    const bool darkEnabled = reticleDarkEnabled(&band, 1);
    for (int i = 0; i < roi.w * roi.h; ++i) {
        const auto* p = s.data.data() + (roi.y + i / roi.w) * s.step + (roi.x + i % roi.w) * 3;
        const bool color = reticleColorMatchBgr(&band, 1, box, p[0], p[1], p[2]);
        const bool dark = darkEnabled && reticleDarkInTrackingArea(
                roi.x + i % roi.w, roi.y + i / roi.w, s.w, s.h) &&
            reticleDarkStroke(s.data.data(), s.step, s.w, s.h,
                roi.x + i % roi.w, roi.y + i / roi.w);
        const bool soft = reticleSoftInTrackingArea(
                roi.x + i % roi.w, roi.y + i / roi.w, s.w, s.h) &&
            reticleSoftColorMatchBgr(&band, 1, p[0], p[1], p[2]);
        const bool dot = color && reticleDotSeedArea(roi.x + i % roi.w, roi.y + i / roi.w, dotRoi);
        mask[i] = static_cast<unsigned char>((color ? 1 : 0) | (dark ? 2 : 0) |
            (soft ? 4 : 0) | (dot ? 8 : 0));
    }
    unsigned long long key = 0;
    for (int i = roi.w * roi.h - 1; i >= 0; --i) {
        if (mask[i] & 8) {
            auto c = compactReticleCandidate(mask.data(), roi.w, roi.h, s.data.data(), s.step,
                roi.x, roi.y, i % roi.w, i / roi.w, s.w / 2, s.h / 2, 4);
            if (!c.key) c = compactReticleCandidate(mask.data(), roi.w, roi.h, s.data.data(), s.step,
                roi.x, roi.y, i % roi.w, i / roi.w, s.w / 2, s.h / 2, 4, true);
            if (c.key > key) key = c.key;
        }
        auto shape = shapedReticleCandidate(mask.data(), roi.w, roi.h,
            roi.x, roi.y, i % roi.w, i / roi.w, s.w / 2, s.h / 2, 4, 1);
        if (shape.key > key) key = shape.key;
        shape = shapedReticleCandidate(mask.data(), roi.w, roi.h,
            roi.x, roi.y, i % roi.w, i / roi.w, s.w / 2, s.h / 2, 4, 4);
        if (shape.key > key) key = shape.key;
        const auto largeRing = largeRingCandidate(mask.data(), roi.w, roi.h,
            i % roi.w, i / roi.w, roi.x, roi.y, s.w / 2, s.h / 2, 4, 1);
        if (largeRing.key > key) key = largeRing.key;
        if (darkEnabled) {
            shape = shapedReticleCandidate(mask.data(), roi.w, roi.h,
                roi.x, roi.y, i % roi.w, i / roi.w, s.w / 2, s.h / 2, 4, 2);
            if (shape.key > key) key = shape.key;
        }
        if (reticleWhiteEnabled(&band, 1)) {
            const auto whiteCandidate = longWhiteReticleCandidate(s.data.data(),s.step,
                s.w,s.h,roi.x,roi.y,roi.w,i%roi.w,i/roi.w,s.w/2,s.h/2,4);
            if (whiteCandidate.key > key) key = whiteCandidate.key;
        }
        if (darkEnabled) {
            const auto blackCandidate = longBlackReticleCandidate(s.data.data(),s.step,
                s.w,s.h,roi.x,roi.y,roi.w,i%roi.w,i/roi.w,s.w/2,s.h/2,4);
            if (blackCandidate.key > key) key = blackCandidate.key;
        }
    }
    UnifiedResult out;
    if (!key) return out;
    const unsigned int i = 0xffffffffu - static_cast<unsigned int>(key);
    ReticleCandidate c;
    if (key & (1ull << 58)) {
        c = longWhiteReticleCandidate(s.data.data(),s.step,
            s.w,s.h,roi.x,roi.y,roi.w,i%roi.w,i/roi.w,s.w/2,s.h/2,4);
    } else if (key & (1ull << 57)) {
        c = longBlackReticleCandidate(s.data.data(),s.step,
            s.w,s.h,roi.x,roi.y,roi.w,i%roi.w,i/roi.w,s.w/2,s.h/2,4);
    } else if (key & (1ull << 56)) {
        c = shapedReticleCandidate(mask.data(), roi.w, roi.h,
            roi.x, roi.y, i % roi.w, i / roi.w, s.w / 2, s.h / 2, 4, 1);
    } else if (key & (1ull << 60)) {
        c = largeRingCandidate(mask.data(), roi.w, roi.h,
            i % roi.w, i / roi.w, roi.x, roi.y, s.w / 2, s.h / 2, 4, 1);
    } else if (key & (1ull << 59)) {
        c = shapedReticleCandidate(mask.data(), roi.w, roi.h,
            roi.x, roi.y, i % roi.w, i / roi.w, s.w / 2, s.h / 2, 4, 1);
    } else if (key & ((1ull << 63) | (1ull << 62))) {
        const bool relaxed = (key & (1ull << 63)) == 0;
        c = compactReticleCandidate(mask.data(), roi.w, roi.h, s.data.data(), s.step,
            roi.x, roi.y, i % roi.w, i / roi.w, s.w / 2, s.h / 2, 4, relaxed);
    } else {
        c = shapedReticleCandidate(mask.data(), roi.w, roi.h,
            roi.x, roi.y, i % roi.w, i / roi.w, s.w / 2, s.h / 2, 4, 1);
        if (c.key != key) c = shapedReticleCandidate(mask.data(), roi.w, roi.h,
            roi.x, roi.y, i % roi.w, i / roi.w, s.w / 2, s.h / 2, 4, 4);
        if (c.key != key && darkEnabled) c = shapedReticleCandidate(mask.data(), roi.w, roi.h,
            roi.x, roi.y, i % roi.w, i / roi.w, s.w / 2, s.h / 2, 4, 2);
    }
    out.found = true; out.count = c.count;
    out.sumX = c.sumX + roi.x * c.count; out.sumY = c.sumY + roi.y * c.count;
    out.seedX = roi.x + i % roi.w; out.seedY = roi.y + i / roi.w;
    return out;
}
void parity(const Scene& s, const UnifiedBand& band = green) {
    const auto a = detect(s, 4, band), b = deviceStyle(s, band);
    check(a.found == b.found && a.count == b.count && a.sumX == b.sumX && a.sumY == b.sumY &&
        a.seedX == b.seedX && a.seedY == b.seedY, "CPU/device-style count, coordinates and winner match");
}
}
int main() {
    Scene dot; dot.rect(39, 39, 3, 3);
    auto result = detect(dot);
    check(result.found && result.count == 9 && result.sumX == 40 * 9 && result.sumY == 40 * 9,
          "compact optical dot found at its measured center"); parity(dot);
    Scene displaced; displaced.rect(43, 34, 3, 3);
    result = detect(displaced);
    check(result.found && result.sumX == 44 * 9 && result.sumY == 35 * 9,
          "off-center dot is measured instead of forcing the frame center"); parity(displaced);
    Scene far; far.rect(54, 39, 3, 3);
    check(!detect(far).found, "isolated same-color scene speck beyond the default optical area is rejected");
    parity(far);
    Scene tail = dot; tail.rect(42, 40, 17, 1);
    result = detect(tail);
    check(result.found && std::abs(double(result.sumX) / result.count - 40) < 0.5,
          "thin matching laser tail does not drag the optical dot center"); parity(tail);
    Scene nearbyPatch = dot;
    for (int y=36;y<=44;++y) for (int x=45;x<=52;++x) nearbyPatch.pixel(x,y,0,120,0);
    result = detect(nearbyPatch);
    check(result.found && result.sumX == 40 * result.count && result.sumY == 40 * result.count,
          "separate dim same-colour background does not veto a real bright dot"); parity(nearbyPatch);
    Scene spark = dot;
    for (int y=39;y<=41;++y) for (int x=42;x<=56;++x) spark.pixel(x,y,0,120,0);
    check(!detect(spark).found,"connected broad dim splash cannot masquerade as a bright optical dot"); parity(spark);
    Scene blob; blob.rect(25, 20, 28, 28);
    check(!detect(blob).found, "large same-color block cannot turn into a cropped dot"); parity(blob);
    Scene line; line.rect(24, 40, 34, 1);
    check(!detect(line).found, "horizontal laser line is rejected"); parity(line);
    Scene diagonal; for (int i = 24; i < 49; ++i) diagonal.pixel(i, i);
    check(!detect(diagonal).found, "diagonal laser line is rejected"); parity(diagonal);
    Scene cross; cross.rect(40, 33, 1, 15); cross.rect(33, 40, 15, 1);
    result = detect(cross);
    check(result.found && result.sumX == 40 * result.count && result.sumY == 40 * result.count,
          "thin symmetric cross reports its intersection"); parity(cross);
    Scene ring;
    for (int sx : {-1,1}) for (int sy : {-1,1}) {
        ring.pixel(40+sx*5,40); ring.pixel(40,40+sy*5);
        ring.pixel(40+sx*4,40+sy*4);
    }
    result = detect(ring);
    check(result.found && result.sumX == 40 * result.count && result.sumY == 40 * result.count,
          "hollow symmetric ring reports its center"); parity(ring);
    Scene shiftedRing;
    for (int sx : {-1,1}) for (int sy : {-1,1}) {
        shiftedRing.pixel(44+sx*5,40); shiftedRing.pixel(44,40+sy*5);
        shiftedRing.pixel(44+sx*4,40+sy*4);
    }
    result = detect(shiftedRing);
    check(result.found && result.sumX == 44 * result.count && result.sumY == 40 * result.count,
          "off-center ring uses its geometric center"); parity(shiftedRing);
    Scene largeRing;
    for (int y = 18; y < 62; ++y) for (int x = 18; x < 62; ++x) {
        const int d2 = (x - 40) * (x - 40) + (y - 40) * (y - 40);
        if (d2 >= 12 * 12 && d2 <= 14 * 14) largeRing.pixel(x, y);
    }
    result = detect(largeRing);
    check(result.found && result.sumX == 40 * result.count && result.sumY == 40 * result.count,
          "large hollow ring beats a bright edge and reports its center"); parity(largeRing);
    Scene chevron;
    chevron.pixel(40, 40);
    for (int d=2; d<=8; ++d) { chevron.pixel(40-d,40+d); chevron.pixel(40+d,40+d); }
    result = detect(chevron);
    check(result.found && result.sumX == 40 * result.count && result.sumY == 40 * result.count,
          "symmetric chevron reports its apex"); parity(chevron);
    Scene chevronSpeck = chevron;
    chevronSpeck.rect(49,39,3,3);
    result = detect(chevronSpeck);
    check(result.found && result.sumX == 40 * result.count && result.sumY == 40 * result.count,
          "strong centered chevron beats a nearby compact scene speck"); parity(chevronSpeck);
    Scene inverted;
    inverted.pixel(44, 37);
    for (int d=2; d<=8; ++d) { inverted.pixel(44-d,37-d); inverted.pixel(44+d,37-d); }
    result = detect(inverted);
    check(result.found && result.sumX == 44 * result.count && result.sumY == 37 * result.count,
          "inverted chevron reports its displaced tip"); parity(inverted);
    Scene tee;
    for (int d=-7; d<=7; ++d) tee.pixel(40+d,40);
    for (int d=1; d<=7; ++d) tee.pixel(40,40+d);
    result = detect(tee);
    check(result.found && result.sumX == 40 * result.count && result.sumY == 40 * result.count,
          "three-arm optical T beats its compact stem and reports the junction"); parity(tee);
    Scene mutedCross;
    for (int d=-16; d<=16; ++d) {
        if (d > -6 && d < 6) continue;
        mutedCross.pixel(40+d,40,80,90,120);
        mutedCross.pixel(40,40+d,80,90,120);
    }
    result = detect(mutedCross,4,red);
    check(result.found && result.sumX == 40 * result.count && result.sumY == 40 * result.count,
          "dim separated red reticle lines meet at their inferred intersection"); parity(mutedCross,red);
    Scene etched;
    for (int y=0;y<etched.h;++y) for (int x=0;x<etched.w;++x)
        etched.pixel(x,y,170,170,170);
    for (int d=-7;d<=7;++d) { etched.pixel(40+d,40,0,0,0); etched.pixel(40,40+d,0,0,0); }
    result = detect(etched, 4, black);
    check(result.found && result.sumX == 40 * result.count && result.sumY == 40 * result.count,
          "explicit black preset finds an etched cross on a bright background");
    parity(etched, black);
    Scene thermal(160,160);
    for (int d=25;d<=60;++d) {
        thermal.pixel(80-d,80,255,255,255);
        thermal.pixel(80+d,80,255,255,255);
        thermal.pixel(80,80-d,255,255,255);
    }
    for (int y=82;y<=94;++y) for (int x=75;x<=85;++x)
        thermal.pixel(x,y,255,255,255);
    result = detect(thermal,4,white);
    check(result.found && result.sumX == 80 * result.count && result.sumY == 80 * result.count,
          "long white thermal guide lines locate their intersection through a bright subject");
    parity(thermal,white);
    Scene etchedLong(240,240);
    for (int y=0;y<etchedLong.h;++y) for (int x=0;x<etchedLong.w;++x)
        etchedLong.pixel(x,y,80,80,80);
    for (int d=45;d<=100;++d) {
        etchedLong.pixel(120-d,120,0,0,0);
        etchedLong.pixel(120+d,120,0,0,0);
        etchedLong.pixel(120,120+d,0,0,0);
    }
    result = detect(etchedLong,4,black);
    check(result.found && result.sumX == 120 * result.count && result.sumY == 120 * result.count,
          "long black guide lines locate their open intersection");
    parity(etchedLong,black);
    auto pickedBand = [](int h, int s, int v) {
        const auto b = PickedColorBands(h,s,v).front();
        return UnifiedBand{b.h_low,b.h_high,b.s_min,b.s_max,b.v_min,b.v_max,0};
    };
    const auto pickedWhite=pickedBand(75,10,230);
    const auto pickedBlack=pickedBand(100,20,10);
    check(reticleWhiteEnabled(&pickedWhite,1) && detect(thermal,4,pickedWhite).found,
          "neutral white screen pick enables the thermal shape classifier regardless of hue");
    check(reticleDarkEnabled(&pickedBlack,1) && detect(etchedLong,4,pickedBlack).found,
          "black screen pick enables the etched shape classifier");
    parity(thermal,pickedWhite); parity(etchedLong,pickedBlack);
    Scene pickedRed;
    for(int y=39;y<=41;++y) for(int x=39;x<=41;++x) pickedRed.pixel(x,y,0,0,255);
    const auto edgeBand=pickedBand(0,85,240);
    check(detect(pickedRed,4,edgeBand).found,"edge screen pick keeps the saturated reticle core");
    parity(pickedRed,edgeBand);
    Scene single; single.pixel(40, 40);
    check(!detect(single).found, "isolated color noise is rejected"); parity(single);
    Scene wrong; wrong.pixel(40, 40, 0, 0, 255);
    check(!detect(wrong).found, "disabled colors do not bypass HSV selection");
    check(!detect(dot, 10).found, "minimum physical pixel threshold remains effective");
    Scene small; small.rect(39, 39, 2, 2);
    check(detect(small).found, "four-pixel compressed dot remains detectable"); parity(small);
    Scene hip; hip.rect(48, 38, 3, 3);
    for (int d = -4; d <= 4; ++d) {
        hip.pixel(40+d, 40, 255,255,255); hip.pixel(40,40+d,255,255,255);
    }
    check(!detect(hip).found, "visible white hip cross vetoes a nearby colored scene dot"); parity(hip);
    Scene washed;
    for (int y=38;y<=42;++y) for(int x=38;x<=42;++x)
        if ((x-40)*(x-40)+(y-40)*(y-40)<=5 && (x!=40 || y!=40)) washed.pixel(x,y);
    check(detect(washed).found, "small neutral hole does not discard a compact colored dot"); parity(washed);
    for (int n = 0; n < 80; ++n) {
        Scene scene;
        for (int y = 0; y < scene.h; ++y) for (int x = 0; x < scene.w; ++x) {
            const int value = (x * 37 + y * 19 + n * 13) % 70;
            scene.pixel(x, y, value, value, value);
        }
        scene.rect(35 + n % 9, 35 + n % 5, 3, 3);
        parity(scene);
    }
    std::printf("compact crosshair: %d failures\n", failures);
    return failures ? 1 : 0;
}
