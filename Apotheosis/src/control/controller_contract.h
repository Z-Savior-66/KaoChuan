#pragma once

#include "anchor.h"
#include "deadzone_geometry.h"
#include "selector.h"
#include "types.h"
#include "world_types.h"
#include "macro/control_directive.h"

#include <vector>
#include <cstdint>
#include <functional>

namespace control {

enum class TrackLockState { Existing, New };

struct ClassAimPoint
{
    int classId = -1;
    double yOffset = 0.5;
    double yOffsetMax = 0.5;
    double xOffset = 0.5;
    double xOffsetMax = 0.5;
    bool yWeakeningEnabled = true;
    bool regionsOverride=false,regionsEnabled=false;
    std::vector<AimRegion> regions;
    int offsetMode = 0;
    double pixelXMin = 0, pixelXMax = 0, pixelYMin = 0, pixelYMax = 0;
    bool xWeakeningEnabled = true;
    bool operator==(const ClassAimPoint&) const = default;
};

struct ControllerConfig
{
    int frameWidth = 320;
    int frameHeight = 320;
    int fovWidth = 0, fovHeight = 0;
    bool dynamicFovEnabled = false;
    int dynamicFovSize = 40;
    int dynamicFovShrinkMs = 200;
    int dynamicFovExpandMs = 120;
    ClassBuckets buckets;
    SelectorConfig selector;
    AimPointConfig aimPoint;
    std::vector<ClassAimPoint> classAimPoints;
    // Order in the active hotkey's aim_classes: index 0 has highest priority.
    std::vector<int> classPriorityById;
    bool requireFreshDetection = true;
    bool requireFreshCrosshair = true;
    bool yWeakeningEnabled = false;
    double yWeakeningReturnStrength = .25;
    double yWeakeningTopPercent = 100.;
    double yWeakeningBottomPercent = 0.;
    bool xWeakeningEnabled = false;
    double xWeakeningLeftPercent = 0., xWeakeningRightPercent = 100.;
    double xWeakeningReturnStrength = .25;
    int targetSwitchDelayMs = 0;
    WorldSettings world;
    int worldBank = 0;
    int headClassId = -1, bodyClassId = -1;
    std::string worldContext;
};

struct AimpointRecoil {
    Vec2 offset{};
    bool resetOnTarget = false;
};

struct ControlInput
{
    macros::ControlDirective macro;
    std::vector<Candidate> candidates;
    Vec2 cross{};
    double dtSec = 0.0;
    double trackingDtSec = 0.0; // Capture-frame interval; PID keeps dtSec.
    Vec2 motionEventSum{};      // Successful sends matched to this frame.
    Vec2 pendingMotionPx{};     // Smith Predictor: px of in-flight sends.
    int64_t observationTimeUs = 0;
    uint64_t frameIndex = 0;
    bool detectionFresh = true;
    // A completed, current image may contain zero eligible targets. Keep it
    // distinct from an absent/stale inference result so loss timers advance.
    bool detectionFrameFresh = false;
    bool crosshairFresh = true;
    bool autoFire = false;
    int predictionScopeIndex = 0;
    bool predictionAds = false, predictionFire = false;
    bool predictionConfirmed = true;
    bool firing = false;
    bool curveActive = false;
    // Screen-space recoil displacement, positive right and down.
    double aimpointRecoilYpx = 0.0;
    double aimpointRecoilXpx = 0.0;
    bool aimpointRecoilResetOnTarget = false;
    // Called synchronously after the controller selects the target for this frame.
    std::function<AimpointRecoil(int)> recoilForClass;
    int64_t nowUs = 0;
    uint64_t captureSequence = 0;
    std::shared_ptr<const DepthFrame> depth;
    std::shared_ptr<const WorldView> worldObservation;
};

struct ControlOutput
{
    Vec2 predictionOffset{}; // Extrapolation only, before follow/Smith/PID.
    bool engaged = false;
    bool deadzoneHoldX = false, deadzoneHoldY = false;
    DeadzoneGeometry deadzones;
    Counts counts{};
    Vec2 anchor{};
    Vec2 controlAnchor{};
    Vec2 followStrength{}; // Active profile, after PID config sanitization.
    // Legacy recording fields: error-only states store residual error rate in
    // followMotion and zero in followPreset. Older recordings retain meaning.
    Vec2 followMotion{}, followPreset{};
    int followStateX = 0, followStateY = 0;
    Vec2 cross{};
    Vec2 error{};
    Vec2 fovRadii{};
    Vec2 trackedVelocity{};
    Vec2 derivativeRaw{};
    double leadRequested=0, leadApplied=0, leadLimit=0;
    int leadSamples=0;
    bool leadLimited=false;
    double ballisticPredictionMs=0,ballisticPredictionMsY=0;
    double ballisticRequestedY=0,ballisticAppliedY=0,ballisticLimitY=0;
    int ballisticFlags=0;
    Box targetBox{};
    Box observedTargetBox{};
    bool hasTarget = false;
    bool resetAimpointRecoil = false;
    int targetId = -1;
    Vec2 filteredCenter{};
    TrackLockState lockState = TrackLockState::New;
    int targetClassId = -1;
    WorldView world;

    enum class IdleReason
    {
        None = 0,
        NoCandidates,
        StaleDetection,
        StaleCrosshair,
        BadDt,
        SwitchDelay,
    };
    IdleReason idleReason = IdleReason::None;
};

} // namespace control
