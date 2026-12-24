#pragma once
#include "types.h"
#include "camera_motion.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace control {
inline int depthDimension(int value) { return ((std::clamp(value, 224, 1036) + 7) / 14) * 14; }
struct RangeReference {
    double meters = 200.0;
    double heightRatio = 0.0;
    int classId = -1;
    std::string context;
    double headHeightRatio = 0.0, bodyHeightRatio = 0.0;
    bool operator==(const RangeReference&) const = default;
    bool valid() const { return std::isfinite(meters) && meters > 0 &&
        std::isfinite(heightRatio) && heightRatio > 0 && classId >= 0 && !context.empty(); }
};
struct WorldSettings {
    bool enabled = false;
    bool showScene = true;
    int mode = 0; // 0: 2D memory, 1: 3D with relative inverse-depth model.
    std::string depthModel = "models/depth/depth_anything_v2_small_dynamic.onnx";
    int depthFps = 15;
    int depthWidth = 392, depthHeight = 392;
    double horizontalFov = 60.0; // Effective captured-image FOV, supplied by the user.
    int lostGraceMs = 260, confirmMs = 240, cooldownMs = 500;
    double scoreMargin = 0.25;
    int trainingHeadClass = -1, trainingBodyClass = -1;
    int combatHeadClass = -1, combatBodyClass = -1;
    int previewBank = 0;
    double headBodyHeightRatio = 0.20; // Fallback only when the paired part was not calibrated.
    bool inferVirtualPerson = false;
    int smallTargetHeight = 32;
    bool distanceAimEnabled = false;
    std::vector<int> distanceAimDisabledClasses;
    bool distanceAimForClass(int id) const { return std::find(distanceAimDisabledClasses.begin(),distanceAimDisabledClasses.end(),id)==distanceAimDisabledClasses.end(); }
    double distanceAimThresholdM = 20.0;
    std::array<double,3> nearAimY{.5,.5,.5}, farAimY{.5,.5,.5};
    std::array<double,3> nearAimX{.5,.5,.5}, farAimX{.5,.5,.5};
    std::array<RangeReference, 3> references{}; // default, secondary, scoped
    bool operator==(const WorldSettings&) const = default;
};
inline int worldPart(const WorldSettings& s, int cls, int head = -1, int body = -1) {
    if (cls < 0) return 0;
    if (cls == s.trainingHeadClass || cls == s.combatHeadClass || cls == head) return 1;
    if (cls == s.trainingBodyClass || cls == s.combatBodyClass || cls == body) return 2;
    return 0;
}
inline bool worldPartPair(const WorldSettings& s, int a, int b, int head = -1, int body = -1) {
    if (a < 0 || b < 0 || a == b) return false;
    const auto pair = [=](int h, int d) { return h >= 0 && d >= 0 && ((a == h && b == d) || (a == d && b == h)); };
    return pair(s.trainingHeadClass, s.trainingBodyClass) || pair(s.combatHeadClass, s.combatBodyClass) || pair(head, body);
}
inline double headBodyCost(const Box& head, const Box& body) {
    if (!head.valid() || !body.valid()) return -1;
    const double dx = std::abs(head.centerX() - body.centerX()) / body.w;
    const double dy = (head.centerY() - body.y) / body.h;
    if (head.w > body.w * .85 || head.h > body.h * .7 || dx > .6 || dy < -.45 || dy > .55) return -1;
    return dx * dx + (dy + .05) * (dy + .05);
}
inline double referenceHeight(const WorldSettings& s, const RangeReference& r, int cls,
                              int head = -1, int body = -1) {
    if (!r.valid()) return 0;
    if (cls == r.classId) return r.heightRatio;
    const int part = worldPart(s, cls, head, body), source = worldPart(s, r.classId, head, body);
    const double ratio = std::clamp(s.headBodyHeightRatio, .05, .7);
    if (part == 1) {
        if (r.headHeightRatio > 0) return r.headHeightRatio;
        if (source == 1) return r.heightRatio;
        if (source == 2) return r.heightRatio * ratio;
    }
    if (part == 2) {
        if (r.bodyHeightRatio > 0) return r.bodyHeightRatio;
        if (source == 2) return r.heightRatio;
        if (source == 1) return r.heightRatio / ratio;
    }
    return 0;
}
struct DepthFrame {
    uint64_t sequence = 0, generation = 0;
    int64_t capturedUs = 0;
    int sourceWidth = 0, sourceHeight = 0;
    int width = 0, height = 0;
    std::vector<float> inverseDepth; // Unnormalised model output. Larger = closer.
    double median = 0.0, spread = 0.0;
};
struct DepthSample { double value = 0.0, quality = 0.0; };
// Sample only the interior of the ORIGINAL frame's box, never a newer box on an old map.
inline DepthSample sampleDepth(const DepthFrame& frame, const Box& box) {
    if (!box.valid() || frame.width <= 0 || frame.height <= 0 ||
        frame.sourceWidth <= 0 || frame.sourceHeight <= 0 ||
        frame.inverseDepth.size() != size_t(frame.width) * frame.height) return {};
    std::vector<double> values;
    std::vector<size_t> pixels;
    for (int iy = 1; iy <= 5; ++iy) for (int ix = 1; ix <= 5; ++ix) {
        const double u = box.x + box.w * (0.25 + ix / 12.0);
        const double v = box.y + box.h * (0.15 + iy / 10.0);
        if (u < 0 || v < 0 || u >= frame.sourceWidth || v >= frame.sourceHeight) continue;
        const int x = std::clamp(int(u * frame.width / frame.sourceWidth), 0, frame.width-1);
        const int y = std::clamp(int(v * frame.height / frame.sourceHeight), 0, frame.height-1);
        const size_t pixel = size_t(y)*frame.width+x;
        if (std::find(pixels.begin(), pixels.end(), pixel) != pixels.end()) continue;
        pixels.push_back(pixel);
        const double q = frame.inverseDepth[pixel];
        if (std::isfinite(q) && q > 0) values.push_back(q);
    }
    if (values.size() < 9) return {};
    std::sort(values.begin(), values.end());
    const double median = values[values.size()/2];
    const double spread = values[values.size()*3/4] - values[values.size()/4];
    return {median, std::clamp(1.0 - spread / std::max(median, 1e-6), 0.0, 1.0)};
}
struct WorldPart { int classId = -1; Box box{}; };
struct WorldTarget {
    int id = -1, classId = -1;
    Box box{};
    double confidence = 0.0, rangeMeters = -1.0;
    double inverseDepth = 0.0, depthQuality = 0.0;
    double x = 0, y = 0, z = 0; // Relative 3D coordinates, NOT metric world coordinates.
    int64_t lastSeenUs = 0, depthUs = 0, rangeUs = 0;
    bool observed = false, locked = false;
    int rangeState = 1; // 0: available, 1: no reference, 2: wrong geometry, 3: unmapped class.
    std::vector<WorldPart> parts;
    bool inferredPerson = false;
    Box inferredBox{}; // Presentation geometry only. Never a new detector/control candidate.
    Box projectedBox{}; // Camera-compensated coast geometry; never a detector measurement.
    bool stable = true, outOfView = false;
    double rawRangeMeters = -1; // Current-frame size estimate, before temporal stabilisation.
};
inline std::optional<double> distanceAimY(const WorldSettings& settings, int bank,
                                         const WorldTarget& target, int64_t observationUs) {
    if (!settings.enabled || !settings.distanceAimEnabled || !target.observed ||
        target.rangeState != 0 || target.rangeUs != observationUs || observationUs <= 0 ||
        !std::isfinite(target.rangeMeters) || target.rangeMeters <= 0 ||
        !std::isfinite(settings.distanceAimThresholdM) || settings.distanceAimThresholdM <= 0)
        return {};
    const int selected=std::clamp(bank,0,2);
    const double y=target.rangeMeters<=settings.distanceAimThresholdM
        ?settings.nearAimY[selected]:settings.farAimY[selected];
    return std::isfinite(y)?std::optional<double>(std::clamp(y,-1.,3.)):std::nullopt;
}
inline std::optional<Vec2> distanceAimPoint(const WorldSettings& settings,int bank,const WorldTarget& target,int64_t observationUs) {
    const auto y=distanceAimY(settings,bank,target,observationUs);if(!y)return {};
    const int selected=std::clamp(bank,0,2);
    const double x=target.rangeMeters<=settings.distanceAimThresholdM?settings.nearAimX[selected]:settings.farAimX[selected];
    if(!std::isfinite(x))return {};
    return Vec2{std::clamp(x,0.,1.),*y};
}

struct WorldView {
    std::vector<WorldTarget> targets;
    int lockedId = -1, challengerId = -1;
    int confirmRemainingMs = 0, graceRemainingMs = 0;
    std::string reason;
    int64_t timeUs = 0;
    int mode = 0;
    int previousTargetId = -1;
    int64_t switchedUs = 0;
    double previousX = 0, previousY = 0, previousZ = 0;
    uint64_t sequence = 0;
    int64_t capturedUs = 0;
    int sourceWidth = 0, sourceHeight = 0, bank = 0;
    std::string context;
    CameraMotion cameraMotion;
    ImageTransform cameraPose; // Cumulative image warp; lets a slower UI include skipped detector frames.
    uint64_t cameraEpoch = 0;
};
inline void measureWorldTarget(WorldTarget& t, const WorldSettings& s, int bank,
                               const std::string& context, int height, int64_t us,
                               int head = -1, int body = -1) {
    t.rawRangeMeters=-1;
    const auto& ref = s.references[std::clamp(bank, 0, 2)];
    if (!ref.valid() || height <= 0) { t.rangeMeters = -1;t.rangeState=1;return; }
    if(ref.context!=context){t.rangeMeters=-1;t.rangeState=2;return;}
    double reference = 0, boxHeight = 0;
    auto consider = [&](int cls, const Box& box) {
        const double r = referenceHeight(s, ref, cls, head, body);
        if (r > 0 && box.h > boxHeight) { reference = r; boxHeight = box.h; }
    };
    if (t.parts.empty()) consider(t.classId, t.box);
    else for (const auto& p : t.parts) consider(p.classId, p.box);
    if (reference > 0 && boxHeight > 0) {
        t.rangeMeters = ref.meters * reference * height / boxHeight;
        t.rawRangeMeters=t.rangeMeters;
        t.rangeUs = us;
        t.rangeState=0;
    } else {t.rangeMeters = -1;t.rangeState=3;}
}
inline int worldEntityForPart(const WorldView& view, int cls, const Box& box) {
    int id = -1; double best = 0;
    for (const auto& t : view.targets) if (t.observed) {
        const auto consider = [&](int c, const Box& b) {
            if (c != cls || !b.valid() || !box.valid()) return;
            const double l = std::max(b.x, box.x), r = std::min(b.x+b.w, box.x+box.w);
            const double top = std::max(b.y, box.y), bottom = std::min(b.y+b.h, box.y+box.h);
            const double intersection = std::max(0.,r-l)*std::max(0.,bottom-top);
            const double iou = intersection / std::max(1.,b.area()+box.area()-intersection);
            if (iou > .45 && iou > best) { best = iou; id = t.id; }
        };
        if (t.parts.empty()) consider(t.classId,t.box);
        else for (const auto& p : t.parts) consider(p.classId,p.box);
    }
    return id;
}
} // namespace control
