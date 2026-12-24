#pragma once

#include "control/controller_contract.h"
#include "crosshair/max_deviation.h"
#include "runtime/frame_crosshair.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

namespace runtime {

struct ClassCrosshairSettings {
    int classId = -1;
    double offsetX = 0.0;        // Detection pixels, +right
    double offsetY = 0.0;        // Detection pixels, +down
    double minConfidence = 0.0;  // 0 = follow global confidence threshold
    int fovWidth = 0;            // 0 = full frame width; >0 = centered search FOV width (px)
    int fovHeight = 0;           // 0 = full frame height; >0 = centered search FOV height (px)
    double maxDevXPercent = 50.0;
    double maxDevYPercent = 50.0;
    bool colorEnhance = false;
};

struct ClassCrosshairCandidate {
    control::Box box{};
    control::Vec2 rawCenter{};
    control::Vec2 adjusted{};
    double confidence = 0.0;
};

inline bool withinClassCrosshairFov(double x, double y, int width, int height,
                                    int fovWidth, int fovHeight) {
    if (width <= 0 || height <= 0 || !std::isfinite(x) || !std::isfinite(y))
        return false;
    if (x < 0.0 || x > static_cast<double>(width) ||
        y < 0.0 || y > static_cast<double>(height))
        return false;
    if (fovWidth > 0 && std::abs(x - width * 0.5) > fovWidth * 0.5 + 1e-6)
        return false;
    if (fovHeight > 0 && std::abs(y - height * 0.5) > fovHeight * 0.5 + 1e-6)
        return false;
    return true;
}

inline std::optional<ClassCrosshairCandidate> selectClassCrosshairCandidate(
    const std::vector<control::Candidate>& detections,
    const ClassCrosshairSettings& settings,
    double globalConfidence,
    int frameWidth,
    int frameHeight,
    std::optional<control::Vec2> referencePoint = std::nullopt,
    std::optional<control::Vec2> colorHint = std::nullopt)
{
    if (settings.classId < 0 || frameWidth <= 0 || frameHeight <= 0)
        return std::nullopt;

    const double offX = std::isfinite(settings.offsetX)
        ? std::clamp(settings.offsetX, -512.0, 512.0) : 0.0;
    const double offY = std::isfinite(settings.offsetY)
        ? std::clamp(settings.offsetY, -512.0, 512.0) : 0.0;
    const bool explicitConf = std::isfinite(settings.minConfidence) && settings.minConfidence > 0.0;
    const double minConf = explicitConf
        ? std::clamp(settings.minConfidence, 0.0, 1.0)
        : std::clamp(globalConfidence, 0.0, 1.0);
    const control::Vec2 ref = referencePoint.value_or(
        control::Vec2{frameWidth * 0.5, frameHeight * 0.5});
    const double normScale = std::max(24.0, std::min(frameWidth, frameHeight) * 0.25);

    std::optional<ClassCrosshairCandidate> best;
    double bestScore = std::numeric_limits<double>::infinity();

    for (const auto& c : detections) {
        if (c.classId != settings.classId || !c.box.valid())
            continue;
        if (explicitConf ? (c.confidence + 1e-6 < minConf) : (c.confidence <= minConf))
            continue;
        const control::Vec2 rawCenter = c.box.center();
        if (!withinClassCrosshairFov(rawCenter.x, rawCenter.y, frameWidth, frameHeight,
                                     settings.fovWidth, settings.fovHeight))
            continue;
        const control::Vec2 adjusted{
            std::clamp(rawCenter.x + offX, 0.0, static_cast<double>(frameWidth)),
            std::clamp(rawCenter.y + offY, 0.0, static_cast<double>(frameHeight))
        };
        if (!crosshair::withinMaxDeviation(adjusted.x, adjusted.y, frameWidth, frameHeight,
                                           settings.maxDevXPercent, settings.maxDevYPercent))
            continue;

        const double dist = std::hypot(adjusted.x - ref.x, adjusted.y - ref.y);
        double score = dist / normScale - 0.85 * std::clamp(c.confidence, 0.0, 1.0);

        if (settings.colorEnhance && colorHint) {
            const double gateX = std::max(10.0, c.box.w * 0.60);
            const double gateY = std::max(10.0, c.box.h * 0.60);
            const control::Vec2 shiftedCol{colorHint->x + offX, colorHint->y + offY};
            const bool agreesDirect =
                std::abs(colorHint->x - adjusted.x) <= gateX &&
                std::abs(colorHint->y - adjusted.y) <= gateY;
            const bool agreesShifted =
                std::abs(shiftedCol.x - adjusted.x) <= gateX &&
                std::abs(shiftedCol.y - adjusted.y) <= gateY;
            if (agreesDirect || agreesShifted)
                score -= 1.25;
        }

        if (score < bestScore) {
            bestScore = score;
            best = ClassCrosshairCandidate{c.box, rawCenter, adjusted, c.confidence};
        }
    }
    return best;
}

// Primary: model crosshair class (with X/Y offset, confidence, search FOV).
// Auxiliary (when colorEnhance is enabled): same-frame crosshair color finder
// refines sub-pixel position when spatially consistent with the model box,
// ignores stray background color outside the model gate, and bridges brief
// model misses near the tracked crosshair.
class ClassCrosshairResolver {
public:
    // Numeric values 0..2 align with CrosshairFrameHold::Source for overlay compatibility.
    enum class Source {
        Center = 0,
        ClassCurrentFrame = 1,
        PreviousFrame = 2,
        ClassColorFused = 3,
        ColorAssist = 4,
    };

    struct Result {
        double x = 0.0;
        double y = 0.0;
        Source source = Source::Center;
        bool fresh = false;
        bool classHit = false;
        bool colorHit = false;
        control::Box matchedBox{};
    };

    void reset() { *this = ClassCrosshairResolver{}; }
    int ageFrames() const { return misses_; }

    Result resolve(const FrameContext& frame,
                   const std::vector<control::Candidate>& detections,
                   const ClassCrosshairSettings& settings,
                   double globalConfidence,
                   const FrameCrosshair& colorPivot,
                   int hotkey,
                   int resolution,
                   int outputHeight,
                   int batchVersion,
                   bool allowPreviousColor = false)
    {
        outputHeight = outputHeight > 0 ? outputHeight : resolution;
        const Result center{resolution * 0.5, outputHeight * 0.5, Source::Center, false, false, false, {}};
        if (hotkey < 0 || resolution <= 0 || outputHeight <= 0 ||
            frame.width <= 0 || frame.height <= 0 || settings.classId < 0) {
            reset();
            return center;
        }

        const double offX = std::isfinite(settings.offsetX)
            ? std::clamp(settings.offsetX, -512.0, 512.0) : 0.0;
        const double offY = std::isfinite(settings.offsetY)
            ? std::clamp(settings.offsetY, -512.0, 512.0) : 0.0;

        const bool changed = hotkey_ != hotkey || resolution_ != resolution ||
            height_ != outputHeight || classId_ != settings.classId ||
            colorEnhance_ != settings.colorEnhance ||
            std::abs(offsetX_ - offX) > 1e-6 || std::abs(offsetY_ - offY) > 1e-6 ||
            lastFrame_.width != frame.width || lastFrame_.height != frame.height;
        const bool backwards = seen_ &&
            ((frame.sequence && lastFrame_.sequence && frame.sequence < lastFrame_.sequence) ||
             (frame.captured_ns && lastFrame_.captured_ns && frame.captured_ns < lastFrame_.captured_ns));
        if (changed || backwards)
            reset();

        const bool identified = frame.sequence != 0 || frame.captured_ns != 0;
        if (seen_ && frame.sequence == lastFrame_.sequence &&
            frame.captured_ns == lastFrame_.captured_ns &&
            (identified || batchVersion == lastBatch_)) {
            return result_;
        }

        const auto step = seen_ && frame.sequence > lastFrame_.sequence && lastFrame_.sequence
            ? frame.sequence - lastFrame_.sequence : uint64_t{1};

        hotkey_ = hotkey;
        resolution_ = resolution;
        height_ = outputHeight;
        classId_ = settings.classId;
        colorEnhance_ = settings.colorEnhance;
        offsetX_ = offX;
        offsetY_ = offY;
        lastFrame_ = frame;
        lastBatch_ = batchVersion;
        seen_ = true;

        std::optional<control::Vec2> colorPoint;
        if (settings.colorEnhance) {
            if (const auto hit = colorPivot.forDetection(frame, hotkey, resolution, outputHeight,
                                                         allowPreviousColor ? 3 : 0)) {
                colorPoint = control::Vec2{hit->x, hit->y};
            }
        }

        const std::optional<control::Vec2> ref = haveRetained_
            ? std::optional<control::Vec2>(control::Vec2{retained_.x, retained_.y})
            : std::nullopt;
        const auto modelHit = selectClassCrosshairCandidate(
            detections, settings, globalConfidence, resolution, outputHeight, ref, colorPoint);

        if (modelHit) {
            double outX = modelHit->adjusted.x;
            double outY = modelHit->adjusted.y;
            Source src = Source::ClassCurrentFrame;

            if (settings.colorEnhance && colorPoint) {
                const double gateX = std::max(10.0, modelHit->box.w * 0.60);
                const double gateY = std::max(10.0, modelHit->box.h * 0.60);
                const control::Vec2 direct = *colorPoint;
                const control::Vec2 shifted{
                    std::clamp(colorPoint->x + offX, 0.0, static_cast<double>(resolution)),
                    std::clamp(colorPoint->y + offY, 0.0, static_cast<double>(outputHeight))
                };
                const double dDirect = std::hypot(direct.x - outX, direct.y - outY);
                const double dShifted = std::hypot(shifted.x - outX, shifted.y - outY);
                const control::Vec2 aligned = dShifted + 1e-6 < dDirect ? shifted : direct;

                const double dx = std::abs(aligned.x - outX);
                const double dy = std::abs(aligned.y - outY);
                if (dx <= gateX && dy <= gateY) {
                    const double ratio = std::clamp(std::max(dx / gateX, dy / gateY), 0.0, 1.0);
                    const double wColor = 0.70 * (1.0 - ratio * ratio);
                    outX = std::clamp(outX * (1.0 - wColor) + aligned.x * wColor,
                                      0.0, static_cast<double>(resolution));
                    outY = std::clamp(outY * (1.0 - wColor) + aligned.y * wColor,
                                      0.0, static_cast<double>(outputHeight));
                    src = Source::ClassColorFused;

                    const double rawDeltaX = modelHit->adjusted.x - colorPoint->x;
                    const double rawDeltaY = modelHit->adjusted.y - colorPoint->y;
                    const double maxDelta = std::max(24.0, std::max(gateX, gateY) + std::hypot(offX, offY));
                    const double clampedDx = std::clamp(rawDeltaX, -maxDelta, maxDelta);
                    const double clampedDy = std::clamp(rawDeltaY, -maxDelta, maxDelta);
                    if (!haveColorDelta_) {
                        colorDelta_ = {clampedDx, clampedDy};
                        haveColorDelta_ = true;
                    } else {
                        colorDelta_.x = colorDelta_.x * 0.75 + clampedDx * 0.25;
                        colorDelta_.y = colorDelta_.y * 0.75 + clampedDy * 0.25;
                    }
                }
            }

            misses_ = 0;
            modelMissStreak_ = 0;
            retained_ = {outX, outY, Source::PreviousFrame, false, false, false, {}};
            haveRetained_ = true;
            result_ = {outX, outY, src, true, true, colorPoint.has_value(), modelHit->box};
            return result_;
        }

        // Model missed this frame: if color enhancement is enabled and a color hit is available,
        // accept it when it stays inside FOV/deviation and plausible motion radius from the last anchor.
        const int stepInt = static_cast<int>(step > 8 ? 8 : step);
        if (settings.colorEnhance && colorPoint) {
            const double assistX = std::clamp(
                colorPoint->x + (haveColorDelta_ ? colorDelta_.x : 0.0),
                0.0, static_cast<double>(resolution));
            const double assistY = std::clamp(
                colorPoint->y + (haveColorDelta_ ? colorDelta_.y : 0.0),
                0.0, static_cast<double>(outputHeight));
            const bool insideBounds =
                withinClassCrosshairFov(assistX, assistY, resolution, outputHeight,
                                        settings.fovWidth, settings.fovHeight) &&
                crosshair::withinMaxDeviation(assistX, assistY, resolution, outputHeight,
                                              settings.maxDevXPercent, settings.maxDevYPercent);
            const int nextModelMiss = std::min(16, modelMissStreak_ + stepInt);
            bool motionOk = true;
            if (haveRetained_ && modelMissStreak_ <= 8) {
                const double allowedRadius = std::max(48.0, 20.0 + 18.0 * std::min(nextModelMiss, 8));
                motionOk = std::hypot(assistX - retained_.x, assistY - retained_.y) <= allowedRadius;
            }
            if (insideBounds && motionOk) {
                misses_ = 0;
                modelMissStreak_ = nextModelMiss;
                retained_ = {assistX, assistY, Source::PreviousFrame, false, false, false, {}};
                haveRetained_ = true;
                result_ = {assistX, assistY, Source::ColorAssist, true, false, true, {}};
                return result_;
            }
        }

        modelMissStreak_ = std::min(16, modelMissStreak_ + stepInt);
        misses_ += static_cast<int>(step > 4 ? 4 : step);
        if (misses_ > 3) {
            misses_ = 4;
            haveRetained_ = false;
        }
        result_ = haveRetained_ ? retained_ : center;
        return result_;
    }

private:
    FrameContext lastFrame_{};
    int hotkey_ = -1;
    int resolution_ = 0;
    int height_ = 0;
    int classId_ = -1;
    bool colorEnhance_ = false;
    double offsetX_ = 0.0;
    double offsetY_ = 0.0;
    int lastBatch_ = 0;
    int misses_ = 0;
    int modelMissStreak_ = 0;
    bool seen_ = false;
    bool haveRetained_ = false;
    bool haveColorDelta_ = false;
    control::Vec2 colorDelta_{};
    Result retained_{};
    Result result_{};
};

} // namespace runtime
