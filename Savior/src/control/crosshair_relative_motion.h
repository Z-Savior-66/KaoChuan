#pragma once

#include "controller_contract.h"
#include "recovered_tracker.h"

namespace control {

// The optical reference is an observed position, not a mouse send. Subtract it
// BEFORE filtering velocity, so common target/reticle motion cancels before the
// nonlinear stop/reversal gates. Smith's pending input remains successful sends.
class CrosshairRelativeMotion
{
public:
    struct Result {
        Vec2 velocity{}, predictVelocity{}, maneuver{};
        bool referenceChanged = false;
        bool observationReseeded = false;
    };

    Result update(bool enabled, const RecoveredTrack& target, const ControlInput& in,
                  const RecoveredTrackerConfig& config)
    {
        Result result{target.velocity, target.predictVelocity, target.maneuver};
        if (!enabled) { reset(); return result; }
        const bool optical = in.crosshairReference != CrosshairReference::Center;
        result.referenceChanged = haveReference_ && optical != optical_;
        haveReference_ = true;
        optical_ = optical;

        if (!optical || !in.detectionFresh ||
            !finite(in.cross) || !target.observedBox.valid()) {
            observer_.reset();
            absoluteObserver_.reset();
            ready_ = false;
            pendingMoves_ = {};
            held_ = false;
            return result;
        }
        const bool sameTarget = ready_ && targetId_ == target.id && classId_ == target.classId;
        // Only real paired observations advance the relative filter. While a
        // cached point is displayed, retain its estimated velocity contribution
        // and let newly observed target motion react through the original FF.
        // Sum the complete send interval for the next optical observation.
        if (!in.crosshairFresh) {
            if (sameTarget) {
                if (newFrame(in)) pendingMoves_ += in.motionEventSum;
                noteFrame(in);
                held_ = true;
                result.velocity = previousResult_.velocity + target.velocity - previousAbsoluteVelocity_;
                result.predictVelocity = previousResult_.predictVelocity + target.predictVelocity - previousAbsolutePrediction_;
                if ((previousResult_.predictVelocity-previousAbsolutePrediction_).normSq() > 1e-16)
                    result.maneuver = {};
            } else {
                observer_.reset(); absoluteObserver_.reset(); ready_ = false; pendingMoves_ = {}; held_ = false;
            }
            return result;
        }
        if (ready_ && targetId_ == target.id && classId_ == target.classId &&
            in.observationTimeUs > 0 && in.observationTimeUs == previousUs_ &&
            in.captureSequence == previousSequence_) {
            result = previousResult_;
            result.referenceChanged = false;
            result.observationReseeded = false;
            return result;
        }
        double dt = in.trackingDtSec > 0.0 ? in.trackingDtSec : in.dtSec;
        const bool changed = !ready_ || targetId_ != target.id || classId_ != target.classId;
        const bool discontinuity = ready_ && previousUs_ > 0 && in.observationTimeUs > 0 &&
            (in.observationTimeUs <= previousUs_ || in.observationTimeUs-previousUs_ > 200000);
        if (changed || discontinuity) { observer_.reset(); absoluteObserver_.reset(); }
        // A cached interval spans several detection images. Its observed
        // displacement and successful sends must use that entire interval.
        else if ((held_ || !(in.trackingDtSec > 0.0)) && previousUs_ > 0 && in.observationTimeUs > previousUs_)
            dt = (in.observationTimeUs-previousUs_)*1e-6;
        if (!(dt > 0.0) || !std::isfinite(dt)) {
            observer_.reset(); absoluteObserver_.reset(); ready_ = false; pendingMoves_ = {}; held_ = false; return result;
        }

        Candidate relative{target.observedBox, target.classId, target.confidence};
        relative.box.x -= in.cross.x;
        relative.box.y -= in.cross.y;
        result.observationReseeded = changed || discontinuity ||
            (held_ && (in.cross-lastInputCross_).normSq() > 1e-12);
        Vec2 moves = in.motionEventSum;
        if (!changed && !discontinuity) {
            moves = pendingMoves_;
            if (newFrame(in)) moves += in.motionEventSum;
        }
        const auto& motion = observer_.update(relative, dt, moves, config, target);
        const auto& absolute = absoluteObserver_.update(
            {target.observedBox, target.classId, target.confidence}, dt, moves, config, target);
        // Both observers run at the optical observation rate. Their difference
        // supplies only the reticle correction; target FF keeps its original
        // full-rate response even if optical sampling is throttled or cached.
        result.velocity = target.velocity + motion.velocity - absolute.velocity;
        result.predictVelocity = target.predictVelocity + motion.predictVelocity - absolute.predictVelocity;
        result.maneuver = motion.maneuver;
        if ((motion.predictVelocity-absolute.predictVelocity).normSq() < 1e-16)
            result.maneuver = target.maneuver;
        previousUs_ = in.observationTimeUs;
        previousSequence_ = in.captureSequence;
        targetId_ = target.id; classId_ = target.classId;
        ready_ = true;
        previousResult_ = result;
        previousAbsoluteVelocity_ = target.velocity;
        previousAbsolutePrediction_ = target.predictVelocity;
        pendingMoves_ = {};
        held_ = false;
        noteFrame(in);
        return result;
    }

    void reset() { *this = CrosshairRelativeMotion{}; }

private:
    static bool finite(Vec2 v) { return std::isfinite(v.x) && std::isfinite(v.y); }
    bool newFrame(const ControlInput& in) const {
        return (in.observationTimeUs <= 0 && in.captureSequence == 0) || in.observationTimeUs != lastInputUs_ ||
            in.captureSequence != lastInputSequence_;
    }
    void noteFrame(const ControlInput& in) {
        lastInputUs_ = in.observationTimeUs; lastInputSequence_ = in.captureSequence;
        lastInputCross_ = in.cross;
    }
    RecoveredMotionObserver observer_, absoluteObserver_;
    Result previousResult_{};
    int targetId_ = -1, classId_ = -1;
    int64_t previousUs_ = 0;
    uint64_t previousSequence_ = 0;
    int64_t lastInputUs_ = 0;
    uint64_t lastInputSequence_ = 0;
    Vec2 pendingMoves_{}, previousAbsoluteVelocity_{}, previousAbsolutePrediction_{}, lastInputCross_{};
    bool held_ = false;
    bool ready_ = false, haveReference_ = false, optical_ = false;
};

} // namespace control
