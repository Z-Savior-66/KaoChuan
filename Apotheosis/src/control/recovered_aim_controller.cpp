#include "recovered_aim_controller.h"
#include "runtime/pipeline_timings.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace control {
namespace {

double distanceToBox(const Vec2& point, const Box& box)
{
    const double dx = std::max({ box.x - point.x, 0.0, point.x - (box.x + box.w) });
    const double dy = std::max({ box.y - point.y, 0.0, point.y - (box.y + box.h) });
    return std::hypot(dx, dy);
}

size_t chooseFresh(const std::vector<RecoveredTrack>& tracks,
                   const std::vector<size_t>& indices, const Vec2& cross)
{
    double minDistance = std::numeric_limits<double>::infinity();
    double maxDistance = 0.0;
    double minArea = std::numeric_limits<double>::infinity();
    double maxArea = 0.0;
    for (size_t index : indices)
    {
        const double d = distanceToBox(cross, tracks[index].box);
        const double a = tracks[index].box.area();
        minDistance = std::min(minDistance, d);
        maxDistance = std::max(maxDistance, d);
        minArea = std::min(minArea, a);
        maxArea = std::max(maxArea, a);
    }
    auto better = [&](size_t a, size_t b) {
        const double da = distanceToBox(cross, tracks[a].box);
        const double db = distanceToBox(cross, tracks[b].box);
        const double aa = tracks[a].box.area(), ab = tracks[b].box.area();
        const double nearA = maxDistance - minDistance > 0.001
            ? std::clamp(1.0 - (da - minDistance) / (maxDistance - minDistance), 0.0, 1.0) : 1.0;
        const double nearB = maxDistance - minDistance > 0.001
            ? std::clamp(1.0 - (db - minDistance) / (maxDistance - minDistance), 0.0, 1.0) : 1.0;
        const double sizeA = maxArea - minArea > 0.001
            ? std::clamp((aa - minArea) / (maxArea - minArea), 0.0, 1.0) : 1.0;
        const double sizeB = maxArea - minArea > 0.001
            ? std::clamp((ab - minArea) / (maxArea - minArea), 0.0, 1.0) : 1.0;
        if (nearA + 0.02 < nearB) return true;
        if (nearB + 0.02 < nearA) return false;
        if (sizeA + 0.02 < sizeB) return true;
        if (sizeB + 0.02 < sizeA) return false;
        if (da > db + 1.0) return true;
        if (db > da + 1.0) return false;
        if (aa + 1.0 < ab) return true;
        if (ab + 1.0 < aa) return false;
        return tracks[b].id < tracks[a].id;
    };
    size_t chosen = indices.front();
    for (size_t i = 1; i < indices.size(); ++i)
        if (better(chosen, indices[i])) chosen = indices[i];
    return chosen;
}

} // namespace

template<PidAlgorithm Algorithm>
void RecoveredAimBranch<Algorithm>::setConfig(const ControllerConfig& config,
                                       const RecoveredPidConfig& requestedPid)
{
    auto pid = requestedPid;
    if constexpr(Algorithm==PidAlgorithm::PredictiveObserved)upgradePrediction(pid.prediction);
    pid.algorithm = int(Algorithm==PidAlgorithm::PredictiveObserved?PidAlgorithm::Observed:Algorithm);
    if (config_.world.enabled != config.world.enabled ||
        config_.worldBank != config.worldBank || config_.worldContext != config.worldContext ||
        config_.world.references != config.world.references ||
        config_.world.trainingHeadClass != config.world.trainingHeadClass || config_.world.trainingBodyClass != config.world.trainingBodyClass ||
        config_.world.combatHeadClass != config.world.combatHeadClass || config_.world.combatBodyClass != config.world.combatBodyClass)
        reset();
    if(config_.aimPoint!=config.aimPoint||config_.classAimPoints!=config.classAimPoints){anchorMotion_.reset();regionCycle_.reset();}
    const auto oldPid = pid_.config();
    pid_.setConfig(pid);
    const auto& cleanPid = pid_.config();
    if (oldPid.hardDeadzoneX != cleanPid.hardDeadzoneX || oldPid.maskX != cleanPid.maskX ||
        oldPid.leadHalfBox != cleanPid.leadHalfBox) deadzoneX_.reset();
    if (oldPid.hardDeadzoneY != cleanPid.hardDeadzoneY || oldPid.maskY != cleanPid.maskY)
        deadzoneY_.reset();
    if (oldPid.algorithm != cleanPid.algorithm ||
        oldPid.motionPixelsPerCountX != cleanPid.motionPixelsPerCountX ||
        oldPid.motionPixelsPerCountY != cleanPid.motionPixelsPerCountY ||
        oldPid.motionDelayMs != cleanPid.motionDelayMs)
        reset(); // never blend velocity learned under two different calibrations
    config_ = config;
    fov_.configure({double(config.fovWidth), double(config.fovHeight)},
                   config.dynamicFovEnabled, config.dynamicFovSize,
                   config.dynamicFovShrinkMs, config.dynamicFovExpandMs);
    tracker_.setFrameSize(config.frameWidth, config.frameHeight);
    tracker_.setMotionConversion({pid_.config().motionPixelsPerCountX,
                                  pid_.config().motionPixelsPerCountY});
}

template<PidAlgorithm Algorithm>
ControlOutput RecoveredAimBranch<Algorithm>::update(const ControlInput& input)
{
    ControlOutput out;
    out.cross = input.cross;
    out.fovRadii = fov_.radii();
    auto releaseFov = [&] {
        if (input.dtSec > 0.0 && std::isfinite(input.dtSec)) fov_.release(input.dtSec);
        else fov_.reset();
        out.fovRadii = fov_.radii();
    };
    if (!(input.dtSec > 0.0) || !std::isfinite(input.dtSec))
    {
        resetCompensation();
        out.idleReason = ControlOutput::IdleReason::BadDt;
        releaseFov();
        return out;
    }
    if(config_.world.enabled&&input.worldObservation&&input.worldObservation->cameraMotion.cut&&
       input.worldObservation->context==config_.worldContext&&input.worldObservation->sequence==input.captureSequence&&
       input.worldObservation->capturedUs==input.observationTimeUs){
        reset();
    }
    const double imageDt = input.trackingDtSec > 0.0 ? input.trackingDtSec : input.dtSec;
    auto pauseOutput = [&](bool briefObservationGap=false,bool sameTrackGap=false) {
        anchorMotion_.pause();regionCycle_.pause();
        if constexpr(Algorithm==PidAlgorithm::PredictiveObserved){
            if((briefObservationGap||sameTrackGap)&&observedPrediction_.hasExtra()){
                resetCompensation(false,false,true);
                observedPrediction_.pause({input.motionEventSum.x*pid_.config().motionPixelsPerCountX,
                                           input.motionEventSum.y*pid_.config().motionPixelsPerCountY},imageDt,input.observationTimeUs);
                return;
            }
        }
        if constexpr (Algorithm == PidAlgorithm::BallisticObserved) {
            if((briefObservationGap && selectedId_>=0)||sameTrackGap){
                const bool keepFollow=briefObservationGap&&selectedId_>=0;
                resetCompensation(keepFollow,true);
                if(!ballisticLead_.pause({input.motionEventSum.x*pid_.config().motionPixelsPerCountX,
                                      input.motionEventSum.y*pid_.config().motionPixelsPerCountY},
                                     imageDt,input.observationTimeUs))compensator_.reset();
                if(!keepFollow)ballisticLead_.resetTracking();
                return;
            }
        }
        resetCompensation();
    };
    // Tracking still advances on empty detections, while PID and direct-output
    // carry are preserved across a plain no-target frame (105/106).
    const bool observationFresh = input.detectionFresh || input.detectionFrameFresh;
    const bool retainSwitchTracks = config_.targetSwitchDelayMs > 0 && !config_.world.enabled;
    auto tracks = tracker_.update(observationFresh ? input.candidates
                                                            : std::vector<Candidate>{},
                                        input.trackingDtSec > 0.0 ? input.trackingDtSec : input.dtSec,
                                        input.motionEventSum, retainSwitchTracks ? selectedId_ : -1,
                                        retainSwitchTracks ? targetSwitchDelay_.pendingId() : -1);
    const int64_t worldNow = input.nowUs > 0 ? input.nowUs : input.observationTimeUs;
    if (config_.world.enabled) {
        if(input.worldObservation && input.worldObservation->context==config_.worldContext &&
           input.worldObservation->sequence==input.captureSequence && input.worldObservation->capturedUs==input.observationTimeUs){
            out.world=*input.worldObservation;
            // Preserve perception's stabilised metres. A newly selected bank can
            // precede the next perception image, so only that scale needs recalculation.
            if(out.world.bank!=config_.worldBank){
                for(auto& t:out.world.targets)if(t.observed)measureWorldTarget(t,config_.world,config_.worldBank,
                    config_.worldContext,config_.frameHeight,input.observationTimeUs,config_.headClassId,config_.bodyClassId);
                out.world.bank=config_.worldBank;
            }
            for(auto& t:tracks)t.id=worldEntityForPart(out.world,t.classId,t.observedBox.valid()?t.observedBox:t.box);
            std::erase_if(tracks,[](const auto& t){return t.id<0;});
        }else{
          tracks = worldMemory_.update(tracks, config_.world, config_.worldBank, config_.worldContext,
            config_.frameWidth, config_.frameHeight, config_.headClassId, config_.bodyClassId,
            input.observationTimeUs, input.captureSequence, worldNow,
            {input.motionEventSum.x * pid_.config().motionPixelsPerCountX,
             input.motionEventSum.y * pid_.config().motionPixelsPerCountY}, input.depth);
          out.world = worldMemory_.view(worldNow, config_.world.mode);
        }
        out.world.previousTargetId = previousWorldTargetId_;
        out.world.switchedUs = worldSwitchedUs_;
        switchPolicy_.telemetry(out.world);
    }
    const bool macroChanged=input.macro.commandSerial!=macroRevision_;
    const bool macroSelect=macroChanged&&(input.macro.command==1||input.macro.command==3);
    if(macroChanged){macroRevision_=input.macro.commandSerial;macroLockedId_=-1;}
    if(macroChanged&&input.macro.command==4){selectedId_=-1;switchPolicy_.reset();targetSwitchDelay_.reset();pauseOutput();releaseFov();return out;}
    if (config_.requireFreshDetection && !observationFresh)
    {
        if (config_.world.enabled) {
            switchPolicy_.select({}, config_.world, worldNow, input.observationTimeUs);
            switchPolicy_.telemetry(out.world);
        }
        pauseOutput(true);
        if (config_.targetSwitchDelayMs > 0) targetSwitchDelay_.miss(input.observationTimeUs);
        out.idleReason = ControlOutput::IdleReason::StaleDetection;
        releaseFov();
        return out;
    }
    const auto noCandidates = [&] {
        macroLockedId_ = -1;
        releaseFov();
        pauseOutput(selectionMisses_<2,true);
        if (++selectionMisses_ >= 3) { selectedId_ = -1; selectedClassId_ = -1; }
        targetSwitchDelay_.miss(input.observationTimeUs);
        out.idleReason = ControlOutput::IdleReason::NoCandidates;
    };
    if (!config_.world.enabled && observationFresh && input.candidates.empty()) {
        // Even when the finder has no crosshair on a blank image, fresh empty
        // observations must release the old target after the existing grace.
        noCandidates();
        return out;
    }
    if (config_.requireFreshCrosshair && !input.crosshairFresh)
    {
        if (config_.world.enabled) { switchPolicy_.pauseChallenge(); switchPolicy_.telemetry(out.world); }
        pauseOutput(true);
        if (config_.targetSwitchDelayMs > 0) targetSwitchDelay_.miss(input.observationTimeUs);
        out.idleReason = ControlOutput::IdleReason::StaleCrosshair;
        releaseFov();
        return out;
    }

    const bool simpleSwitch = config_.targetSwitchDelayMs > 0;
    size_t retained = tracks.size();
    std::vector<size_t> eligible;
    for (size_t index = 0; index < tracks.size(); ++index)
    {
        const auto& track = tracks[index];
        if(input.macro.classId>=0&&track.classId!=input.macro.classId)continue;
        if(macroLockedId_>=0&&track.id!=macroLockedId_)continue;
        if (input.macro.classId<0 && config_.buckets.bucketOf(track.classId) != Bucket::Aim) continue;
        if (track.confidence < config_.selector.minConfOf(track.classId)) continue;
        if (simpleSwitch && track.missedFrames != 0) continue;
        if (!fov_.contains(track.box, input.cross, track.id == selectedId_ || simpleSwitch)) continue;
        if (config_.selector.maxDistancePx > 0.0 &&
            distanceToBox(input.cross, track.box) > config_.selector.maxDistancePx) continue;
        eligible.push_back(index);
        if (simpleSwitch && track.id == selectedId_ &&
            (retained == tracks.size() || track.classId == selectedClassId_))
            retained = index;
    }
    if (retained != tracks.size()) {
        std::erase_if(eligible, [&](size_t i) {
            return tracks[i].id != selectedId_ && !fov_.contains(tracks[i].box, input.cross, false);
        });
    }
    size_t chosen = 0;
    bool reacquired = false;
    if (config_.world.enabled) {
        std::vector<SwitchCandidate> choices;
        int forced = -1;
        double forcedScore = -std::numeric_limits<double>::infinity();
        const auto& reference = config_.world.references[std::clamp(config_.worldBank, 0, 2)];
        int bestRank = std::numeric_limits<int>::max();
        const auto rank = [&](int id) { return id >= 0 && size_t(id) < config_.classPriorityById.size()
            && config_.classPriorityById[size_t(id)] >= 0 ? config_.classPriorityById[size_t(id)]
            : std::numeric_limits<int>::max(); };
        for (auto index : eligible) bestRank = std::min(bestRank, rank(tracks[index].classId));
        for (auto index : eligible) {
            const auto& t = tracks[index];
            const auto it = std::find_if(out.world.targets.begin(), out.world.targets.end(),
                [&](const WorldTarget& w) { return w.id == t.id; });
            const double near = 1.0 - std::clamp(distanceToBox(input.cross, t.box) /
                std::max(1.0, std::hypot(double(config_.fovWidth), double(config_.fovHeight)) * .5), 0., 1.);
            const double quality = std::clamp(t.confidence, 0., 1.);
            // Depth is asynchronous perception, never an extra per-frame gain
            // or a reason to alternate aim identities when its quality flickers.
            const double score = .65 * near + .30 * quality
                - (rank(t.classId) > bestRank ? .4 : 0.);
            const double range = reference.valid() && reference.context == config_.worldContext &&
                it != out.world.targets.end() && it->rangeMeters > 0
                ? it->rangeMeters / reference.meters : 1.;
            auto choice=std::find_if(choices.begin(),choices.end(),[&](const auto& c){return c.id==t.id;});
            if(choice==choices.end())choices.push_back({t.id,score,range});
            else if(score>choice->score)*choice={t.id,score,range};
            if (macroSelect || input.macro.priority) {
                const auto point = macroSelect ? Vec2{input.macro.x,input.macro.y} : input.cross;
                const double d = (t.box.center()-point).normSq();
                const double s = macroSelect || input.macro.priority == 1 ? -d
                    : input.macro.priority == 2 ? d : input.macro.priority == 3 ? t.confidence : t.box.area();
                if (s > forcedScore) { forcedScore = s; forced = t.id; }
            }
        }
        const int selected = switchPolicy_.select(choices, config_.world, worldNow,
                                                  input.observationTimeUs, forced);
        switchPolicy_.telemetry(out.world);
        for (auto& t : out.world.targets) t.locked = t.id == out.world.lockedId;
        auto found=eligible.end();double bestPart=-std::numeric_limits<double>::infinity();
        for(auto i=eligible.begin();i!=eligible.end();++i)if(tracks[*i].id==selected){
            const auto& t=tracks[*i];
            const double score=-(rank(t.classId)>bestRank?1000.:0.)-distanceToBox(input.cross,t.box);
            if(score>bestPart){bestPart=score;found=i;}
        }
        if (found == eligible.end()) {
            releaseFov(); pauseOutput(switchPolicy_.lockedId()>=0);
            if (switchPolicy_.lockedId() < 0) { selectedId_ = -1; selectedClassId_ = -1; macroLockedId_ = -1; }
            targetSwitchDelay_.miss(input.observationTimeUs);
        out.idleReason = ControlOutput::IdleReason::NoCandidates;
            return out;
        }
        chosen = *found;
        reacquired = selectedId_ == selected;
    } else {
    if (eligible.empty())
    {
        noCandidates();
        return out;
    }

    // The UI's class order is a selection priority, not merely display order.
    // Compare distance/size and retain a previous lock only within the best
    // currently visible class rank.
    int bestRank = std::numeric_limits<int>::max();
    for (size_t index : eligible) {
        const int id = tracks[index].classId;
        if (id >= 0 && static_cast<size_t>(id) < config_.classPriorityById.size()) {
            const int rank = config_.classPriorityById[static_cast<size_t>(id)];
            if (rank >= 0) bestRank = std::min(bestRank, rank);
        }
    }
    if (bestRank != std::numeric_limits<int>::max() && !input.macro.priority && !macroSelect) {
        eligible.erase(std::remove_if(eligible.begin(), eligible.end(), [&](size_t index) {
            const int id = tracks[index].classId;
            return id < 0 || static_cast<size_t>(id) >= config_.classPriorityById.size()
                || config_.classPriorityById[static_cast<size_t>(id)] != bestRank;
        }), eligible.end());
    }

    chosen = eligible.front();
    if (selectedId_ >= 0)
        for (size_t index : eligible)
            if (tracks[index].id == selectedId_)
            {
                const double oldArea = std::max(selectedBox_.area(), 1.0);
                const double newArea = std::max(tracks[index].box.area(), 1.0);
                const double ratio = std::max(oldArea, newArea) / std::min(oldArea, newArea);
                const double radius = std::max(0.75 * selectedBox_.diagonal(), 40.0);
                const double distance = (tracks[index].box.center() - selectedBox_.center()).norm();
                // With switch confirmation the tracker may have matched a rapid,
                // feedback-explained camera shift. Keep that same ID's PID state.
                if (ratio <= 3.52 && (distance <= 2.0 * radius || simpleSwitch))
                {
                    chosen = index;
                    reacquired = true;
                }
                break;
            }
    const auto rankOf = [&](int id) {
        return id >= 0 && static_cast<size_t>(id) < config_.classPriorityById.size() &&
            config_.classPriorityById[static_cast<size_t>(id)] >= 0
            ? config_.classPriorityById[static_cast<size_t>(id)]
            : std::numeric_limits<int>::max();
    };
    const bool higherPriorityAvailable = selectedId_ >= 0 && !eligible.empty() &&
        rankOf(tracks[eligible.front()].classId) < rankOf(selectedClassId_);
    if (config_.targetSwitchDelayMs <= 0 && selectedId_ >= 0 && !reacquired && !higherPriorityAvailable && !macroSelect && !input.macro.priority && ++selectionMisses_ < 3)
    {
        releaseFov();
        pauseOutput(true);
        targetSwitchDelay_.miss(input.observationTimeUs);
        out.idleReason = ControlOutput::IdleReason::NoCandidates;
        return out;
    }
    if (!reacquired)
        chosen = chooseFresh(tracks, eligible, input.cross);
    if((macroChanged&&(input.macro.command==1||input.macro.command==3))||input.macro.priority) {
        const bool requested=macroChanged&&(input.macro.command==1||input.macro.command==3);
        auto score=[&](size_t i){const auto& t=tracks[i];const auto point=requested?Vec2{input.macro.x,input.macro.y}:input.cross;
            const double distance=(t.box.center()-point).normSq();
            if(requested||input.macro.priority==1)return -distance;
            if(input.macro.priority==2)return distance;
            if(input.macro.priority==3)return t.confidence;
            return t.box.area();};
        for(auto i:eligible)if(score(i)>score(chosen))chosen=i;
        reacquired=tracks[chosen].id==selectedId_;
    }
    }
    const int64_t switchTs = input.observationTimeUs > 0 ? input.observationTimeUs : input.nowUs;
    const bool acceptedPresent = retained != tracks.size();
    if (acceptedPresent) targetSwitchDelay_.touchAccepted(switchTs);
    if (!targetSwitchDelay_.ready(tracks[chosen].id, switchTs,
                                  macroSelect ? 0 : config_.targetSwitchDelayMs, acceptedPresent)) {
        if (!acceptedPresent) {
            releaseFov();
            pauseOutput(true);
            out.idleReason = ControlOutput::IdleReason::SwitchDelay;
            return out;
        }
        chosen = retained;
        reacquired = true;
    } else if (macroSelect && input.macro.command == 1) macroLockedId_ = tracks[chosen].id;
    if (!reacquired)
    {
        if constexpr(Algorithm==PidAlgorithm::BallisticObserved){
            if(ballisticTargetId_==tracks[chosen].id&&ballisticClassId_==tracks[chosen].classId){
                resetCompensation(false,true);ballisticLead_.resetTracking();
            } else pauseOutput();
        } else if constexpr(Algorithm==PidAlgorithm::PredictiveObserved){
            if(predictionTargetId_==tracks[chosen].id&&predictionClassId_==tracks[chosen].classId&&
               observedPrediction_.hasExtra()&&observedPrediction_.canResume(input.observationTimeUs))
                resetCompensation(false,false,true);
            else pauseOutput();
        } else pauseOutput();
        // Keep the current rectangle while acquiring another eligible target.
    }
    selectionMisses_ = 0;
    const auto& target = tracks[chosen];
    const bool changedTarget = selectedId_ != target.id;
    const bool changedPart = selectedClassId_ != target.classId;
    if (config_.world.enabled && changedTarget && selectedId_ >= 0) {
        previousWorldTargetId_ = selectedId_;
        worldSwitchedUs_ = worldNow;
        out.world.previousTargetId = selectedId_;
        out.world.switchedUs = worldNow;
    }
    selectedId_ = target.id;
    selectedClassId_ = target.classId;
    selectedBox_ = target.box;
    fov_.follow(target.box, input.cross, input.dtSec);
    out.fovRadii = fov_.radii();

    out.targetId = target.id;
    out.targetClassId = target.classId;
    out.targetBox = target.box;
    out.observedTargetBox = target.observedBox.valid()?target.observedBox:target.box;
    out.trackedVelocity = target.velocity;
    out.filteredCenter = target.box.center();
    out.lockState = reacquired ? TrackLockState::Existing : TrackLockState::New;
    out.hasTarget = true;

    AimPointConfig point = config_.aimPoint;
    for (const auto& classPoint : config_.classAimPoints)
        if (classPoint.classId == target.classId)
        {
            point.xOffset = classPoint.xOffset;
            point.xOffsetMax = classPoint.xOffsetMax;
            point.yOffset = classPoint.yOffset;
            point.yOffsetMax = classPoint.yOffsetMax;
            point.pixelX=point.pixelY=classPoint.offsetMode==1;
            point.pixelXMin=classPoint.pixelXMin;point.pixelXMax=classPoint.pixelXMax;
            point.pixelYMin=classPoint.pixelYMin;point.pixelYMax=classPoint.pixelYMax;
            if(classPoint.regionsOverride){point.regionsEnabled=classPoint.regionsEnabled;point.regions=classPoint.regions;}
            break;
        }
    if (anchorTargetId_ != target.id)
    {
        anchorTargetId_ = target.id;
        anchorSampleIndex_ = input.frameIndex;
        anchorMotion_.reset();regionCycle_.reset();
    }
    if(changedPart){leadError_.reset();
        resetObserved(Algorithm==PidAlgorithm::BallisticObserved&&ballisticTargetId_==target.id&&ballisticClassId_==target.classId,
            Algorithm==PidAlgorithm::PredictiveObserved&&predictionTargetId_==target.id&&predictionClassId_==target.classId&&
            observedPrediction_.hasExtra()&&observedPrediction_.canResume(input.observationTimeUs));
        anchorMotion_.reset();regionCycle_.reset();smithLead_.reset();compensator_.reset();}
    // Freeze the sample, not the screen coordinate: the selected position
    // continues to follow the target's current box as it moves or changes size.
    point.motionMode=cleanAimMotionMode(point.motionMode);
    if(input.macro.partX>=0){point.pixelX=false;point.xOffset=point.xOffsetMax=std::clamp(input.macro.partX,0.,1.);point.motionMode&=~2;}
    if(input.macro.partY>=0){point.pixelY=false;point.yOffset=point.yOffsetMax=1-std::clamp(input.macro.partY,0.,1.);point.motionMode&=~1;}
    if(input.macro.partX>=0||input.macro.partY>=0)point.regionsEnabled=false;
    if(input.macro.partY>=0)point.nearestY=false;
    if(point.motionMode&1)point.nearestY=false;
    if((point.pixelX||point.pixelY)&&!std::any_of(point.regions.begin(),point.regions.end(),[](const auto& r){return cleanAimRegion(r).weight>0;}))point.regionsEnabled=false;
    const auto regionSample=regionCycle_.sample(anchorSampleIndex_,point,imageDt);
    const Vec2 basePoint = computeAnchor(out.filteredCenter,target.box,point,regionSample,&input.cross);
    // Start within-region motion after arrival, so its hidden phase cannot
    // accumulate during travel and jump when the transition finishes.
    if(regionCycle_.travelling())anchorMotion_.pause();
    auto motion=anchorMotion_.update(basePoint,out.filteredCenter,target.box,point,regionSample,imageDt);
    const auto transition=regionCycle_.update(motion.point,target.box,imageDt);
    motion.point=transition.point;motion.x|=transition.x;motion.y|=transition.y;
    const bool usingRegion=point.regionsEnabled&&std::any_of(point.regions.begin(),point.regions.end(),[](const auto& r){return cleanAimRegion(r).weight>0;});
    if(!usingRegion){motion.x|=point.pixelX;motion.y|=point.pixelY;}
    Vec2 sampledPoint=motion.point;
    if(config_.world.distanceAimEnabled && config_.world.distanceAimForClass(target.classId)) {
        for(const auto& entity:out.world.targets)if(entity.id==target.id) {
            if(const auto aim=distanceAimPoint(config_.world,config_.worldBank,entity,input.observationTimeUs)) {
                if(input.macro.partX<0){sampledPoint.x=out.filteredCenter.x+(aim->x-.5)*target.box.w;motion.x=false;}
                if(input.macro.partY<0){sampledPoint.y=out.filteredCenter.y+(.5-aim->y)*target.box.h;motion.y=false;}
            }
            break;
        }
    }
    const double maxX = static_cast<double>(std::max(config_.frameWidth - 1, 0));
    const double maxY = static_cast<double>(std::max(config_.frameHeight - 1, 0));
    const double cx = std::round(std::clamp(target.box.centerX(), 0.0, maxX));
    const double cy = std::round(std::clamp(target.box.centerY(), 0.0, maxY));
    const double width = std::max(1.0, std::round(target.box.w));
    const double height = std::max(1.0, std::round(target.box.h));
    const double xRatio = (sampledPoint.x - out.filteredCenter.x) / target.box.w;
    const double yRatio = (sampledPoint.y - out.filteredCenter.y) / target.box.h;
    // The source rounds X to nearest (half away), but truncates Y before
    // clamping. Prediction displacement is added after this base point (21).
    double x = motion.x ? std::clamp(sampledPoint.x,0.0,maxX)
        : std::round(std::clamp(cx + xRatio * width, 0.0, maxX));
    const auto selectedRecoil = input.recoilForClass ? input.recoilForClass(target.classId) :
        AimpointRecoil{{input.aimpointRecoilXpx, input.aimpointRecoilYpx}, input.aimpointRecoilResetOnTarget};
    Vec2 recoil{std::isfinite(selectedRecoil.offset.x) ? selectedRecoil.offset.x : 0.0,
                std::isfinite(selectedRecoil.offset.y) ? selectedRecoil.offset.y : 0.0};
    if (!selectedRecoil.resetOnTarget) recoilWaitingForArrival_ = false;
    else if (changedTarget) recoilWaitingForArrival_ = true;
    if (recoilWaitingForArrival_) {
        recoil = {};
        out.resetAimpointRecoil = true;
        const Box& arrival = target.observedBox.valid() ? target.observedBox : target.box;
        if (input.detectionFresh && target.missedFrames == 0 &&
            input.cross.x >= arrival.x && input.cross.x <= arrival.x + arrival.w &&
            input.cross.y >= arrival.y && input.cross.y <= arrival.y + arrival.h)
            recoilWaitingForArrival_ = false;
    }
    x = std::clamp(x + recoil.x, 0.0, maxX);
    double y = std::clamp((motion.y?sampledPoint.y:std::trunc(cy + yRatio * height)) + recoil.y, 0.0, maxY);
    const auto weakClass=std::find_if(config_.classAimPoints.begin(),config_.classAimPoints.end(),[&](const auto& p){return p.classId==target.classId;});
    const bool weakY=config_.yWeakeningEnabled&&input.firing&&
        (weakClass==config_.classAimPoints.end()||weakClass->yWeakeningEnabled);
    const bool weakX=config_.xWeakeningEnabled&&input.firing&&
        (weakClass==config_.classAimPoints.end()||weakClass->xWeakeningEnabled);
    Box weakBox=target.observedBox.valid()?target.observedBox:target.box;
    const double topPercent=std::isfinite(config_.yWeakeningTopPercent)?std::clamp(config_.yWeakeningTopPercent,0.,100.):100.;
    const double bottomPercent=std::isfinite(config_.yWeakeningBottomPercent)?std::clamp(config_.yWeakeningBottomPercent,0.,topPercent):0.;
    const double originalBottom=weakBox.y+weakBox.h;
    const double bottom=originalBottom-weakBox.h*bottomPercent/100.;
    weakBox.y=originalBottom-weakBox.h*topPercent/100.;weakBox.h=bottom-weakBox.y;
    const bool weakHoldY=weakY&&input.cross.y>=weakBox.y&&input.cross.y<=weakBox.y+weakBox.h;
    if(weakY!=yWeakeningActive_){pid_.resetAxes(false,true);deadzoneY_.reset();macroSmoothed_.y=macroCarry_.y=0;}
    yWeakeningActive_=weakY;
    if(weakY)y=std::clamp(input.cross.y,weakBox.y,weakBox.y+weakBox.h);
    const double rightPercent=std::isfinite(config_.xWeakeningRightPercent)?std::clamp(config_.xWeakeningRightPercent,0.,100.):100.;
    const double leftPercent=std::isfinite(config_.xWeakeningLeftPercent)?std::clamp(config_.xWeakeningLeftPercent,0.,rightPercent):0.;
    const double weakLeft=weakBox.x+weakBox.w*leftPercent/100.;
    const double weakRight=weakBox.x+weakBox.w*rightPercent/100.;
    const bool weakHoldX=weakX&&input.cross.x>=weakLeft&&input.cross.x<=weakRight;
    if(weakX!=xWeakeningActive_){pid_.resetAxes(true,false);deadzoneX_.reset();macroSmoothed_.x=macroCarry_.x=0;}
    xWeakeningActive_=weakX;
    if(weakX)x=std::clamp(input.cross.x,weakLeft,weakRight);
    out.anchor = Vec2{ x, y };
    out.controlAnchor = out.anchor;
    out.error = out.anchor - input.cross;

    RecoveredPidConfig pidConfig = pid_.config();
    // Preserve the original auto-fire deadzone bypass.
    pidConfig.skipDeadzone = input.autoFire &&
        distanceToBox(input.cross, target.box) <= target.box.diagonal() * 0.25;
    pid_.setConfig(pidConfig);
    out.followStrength = {pidConfig.maskX || weakX ? 0.0 : pidConfig.followX,
                          pidConfig.maskY ? 0.0 : pidConfig.followY};
    constexpr bool ballistic = Algorithm == PidAlgorithm::BallisticObserved;
    constexpr bool observed = Algorithm == PidAlgorithm::Observed || Algorithm == PidAlgorithm::PredictiveObserved || ballistic;
    Vec2 velocityFeedforward = target.velocity;
    Vec2 pendingMotion=input.pendingMotionPx;
    Vec2 ballisticResponseConfidence{1,1};
    if constexpr (observed) {
        // Restore the complete 2026-10-26 prediction/compensation path together
        // with its PID; it must not inherit the classic output-demand lead.
        double manual=0,manualY=0;
        Vec2 maneuver;
        if constexpr (ballistic) {
            if(ballisticTargetId_!=target.id)ballisticLead_.reset();
            ballisticTargetId_=target.id;
            ballisticClassId_=target.classId;
            auto predictionConfig=pidConfig;
            predictionConfig.maskX=predictionConfig.maskX||weakX;
            predictionConfig.maskY=predictionConfig.maskY||weakY;
            const auto lead=ballisticLead_.update(target.observedBox.valid()?target.observedBox:target.box,
                {input.motionEventSum.x*pidConfig.motionPixelsPerCountX,input.motionEventSum.y*pidConfig.motionPixelsPerCountY},
                config_.frameWidth,config_.frameHeight,predictionConfig,imageDt,input.observationTimeUs,
                input.detectionFresh && target.missedFrames==0);
            if(lead.restarted){compensator_.reset();observedSmith_.reset();}
            velocityFeedforward=lead.velocity;manual=lead.applied;manualY=lead.appliedY;
            // Prediction quality must not retune the already established
            // tracking response. Lead is only an additional aimpoint offset.
            ballisticResponseConfidence={1,1};
            // The ballistic chain learns/unwinds follow error continuously;
            // noisy stop/turn events must not erase its learned offset either.
            maneuver={};
            out.leadRequested=lead.requested;out.leadApplied=lead.applied;out.leadLimit=lead.limit;
            out.ballisticRequestedY=lead.requestedY;out.ballisticAppliedY=lead.appliedY;out.ballisticLimitY=lead.limitY;
            out.leadLimited=(lead.flags&(BallisticLead::TimeLimit|BallisticLead::TimeLimitY|BallisticLead::OffsetLimit|BallisticLead::OffsetLimitY))!=0;
            out.ballisticPredictionMs=lead.predictionMs;out.ballisticPredictionMsY=lead.predictionMsY;out.ballisticFlags=lead.flags;
        } else {
        velocityFeedforward = observedVelocity_.update(
            target.observedBox.valid() ? target.observedBox.center() : target.box.center(),
            {input.motionEventSum.x * pidConfig.motionPixelsPerCountX,
             input.motionEventSum.y * pidConfig.motionPixelsPerCountY}, imageDt);
        out.trackedVelocity = velocityFeedforward;
        const bool movingX = reacquired && !changedTarget && input.detectionFresh &&
            target.missedFrames == 0 && std::isfinite(velocityFeedforward.x);
        if constexpr(Algorithm==PidAlgorithm::PredictiveObserved){
        auto predictionConfig=pidConfig;predictionConfig.maskY=predictionConfig.maskY||weakY;
        predictionConfig.maskX=predictionConfig.maskX||weakX;
        if(!input.predictionConfirmed)predictionConfig.prediction.mode=0;
        predictionTargetId_=target.id;predictionClassId_=target.classId;
        const auto lead=observedPrediction_.update(target.box,
            target.observedBox.valid()?target.observedBox.center():target.box.center(),
            {input.motionEventSum.x*pidConfig.motionPixelsPerCountX,input.motionEventSum.y*pidConfig.motionPixelsPerCountY},
            velocityFeedforward,observedVelocity_.velocityUncertainty(),imageDt,predictionConfig,
            input.predictionScopeIndex,input.predictionAds,input.predictionFire||input.firing,movingX,config_.frameHeight,input.observationTimeUs,target.classId);
        manual=lead.applied.x;manualY=lead.applied.y;
        maneuver=observedVelocity_.maneuver();
        out.leadRequested = lead.requested.x;
        out.leadApplied = manual;
        out.leadLimit = lead.limit.x;
        out.ballisticRequestedY=lead.requested.y;out.ballisticAppliedY=manualY;out.ballisticLimitY=lead.limit.y;
        }else{
        const auto motionLead = observedLeadMotion_.update(velocityFeedforward.x,
            observedVelocity_.velocityUncertainty().x, imageDt);
        const double vx = movingX ? motionLead.velocity : 0.0;
        const double halfWidth = .5 * target.box.w;
        const double referenceSpeed = std::max(1.0, halfWidth / .040);
        const double desired = !pidConfig.maskX && !weakX ? halfWidth * pidConfig.leadHalfBox *
            vx / std::hypot(vx, referenceSpeed) : 0.0;
        manual = observedLead_.update(desired,
            pidConfig.maskX || weakX ? 0.0 : halfWidth * pidConfig.leadHalfBox,
            halfWidth, imageDt, motionLead.stopped, motionLead.reversed);
        maneuver=observedVelocity_.maneuver();
        out.leadRequested = desired;
        out.leadApplied = manual;
        out.leadLimit = pidConfig.maskX ? 0.0 : halfWidth * pidConfig.leadHalfBox;
        }
        }
        out.trackedVelocity=velocityFeedforward;
        Vec2 macroPrediction=velocityFeedforward*(std::clamp(input.macro.predictionMs,0.,500.)/1000.);
        if constexpr(ballistic)macroPrediction={}; // the ballistic X/Y forecast replaces macro prediction
        if constexpr(Algorithm==PidAlgorithm::PredictiveObserved){
            const int index=std::clamp(input.predictionScopeIndex,0,5);
            if(input.predictionConfirmed&&predictionTriggered(pidConfig.prediction,index,input.predictionAds,input.predictionFire||input.firing)){
                if(pidConfig.prediction.x[index]>0)macroPrediction.x=0;
                if(pidConfig.prediction.y[index]>0)macroPrediction.y=0;
            }
        }
        const Vec2 requested = Vec2{manual, manualY} + macroPrediction;
        out.predictionOffset={weakX||pidConfig.maskX?0:requested.x,weakY||pidConfig.maskY?0:requested.y};
        const double age = input.nowUs > input.observationTimeUs && input.observationTimeUs > 0
            ? (input.nowUs - input.observationTimeUs) * 1e-6 : 0.0;
        const Vec2 smith = observedSmith_.update(velocityFeedforward, pendingMotion,
            pidConfig.motionDelayMs >= 0.0f ? pidConfig.motionDelayMs * 1e-3 : -1.0,
            input.dtSec, age);
        const Vec2 offset = compensator_.update(out.error + requested + smith - pendingMotion,
            {double(config_.frameWidth), double(config_.frameHeight)}, out.followStrength,
            input.observationTimeUs, input.dtSec, maneuver);
        out.controlAnchor = out.anchor + requested + offset + smith;
    } else {
    // A confirmed target maneuver (reversal/sudden stop, from the self-motion-
    // compensated predict velocity) clears the follow lead immediately; normal
    // movement across the aim point keeps it.
    const auto offset = compensator_.update(out.error,
        {double(config_.frameWidth), double(config_.frameHeight)},
        out.followStrength, input.observationTimeUs, input.dtSec, target.maneuver);
    // Compensation telemetry remains original-error rate, independent of FF.
    out.followMotion = compensator_.errorRate();
    // Selected track velocity includes frame-aligned, calibrated self-motion.
    out.followStateX = compensator_.stateX();
    out.followStateY = compensator_.stateY();
    // Extrapolation always uses the maneuver-aware predict velocity (snaps within
    // one observation frame on reversal/stop/new target); the PID feedforward
    // above keeps the frozen smooth velocity.
    // The Smith lead hands back the in-flight motion that the target's own movement
    // explains, so the subtraction of `pendingMotionPx` below only removes what the
    // target cannot account for. It is zero until the send-to-image delay is calibrated.
    const Vec2 smithLead = smithLead_.update(velocityFeedforward, input.pendingMotionPx,
                                             pidConfig.motionDelayMs >= 0.0f ? pidConfig.motionDelayMs * 1e-3 : 0.0,
                                             input.dtSec);
    const Vec2 baseAnchor = out.anchor + offset +
        target.predictVelocity*(std::clamp(input.macro.predictionMs,0.,500.)/1000.) + smithLead;
    if (changedTarget) leadError_.reset();
    const Box& leadBox = target.observedBox.valid() ? target.observedBox : target.box;
    const auto lead = leadError_.update(leadBox.centerX(),
        input.motionEventSum.x * pidConfig.motionPixelsPerCountX, target.box.w,
        input.observationTimeUs, imageDt, input.dtSec,
        input.detectionFresh && target.missedFrames == 0,
        baseAnchor - input.cross - input.pendingMotionPx, velocityFeedforward, pid_);
    out.leadRequested = lead.requested;
    out.leadApplied = lead.applied;
    out.leadLimit = lead.limit;
    out.leadSamples = lead.samples;
    out.leadLimited = lead.limited;
    out.controlAnchor = baseAnchor + Vec2{lead.applied,0.0};
    const auto extrapolation=Vec2{lead.applied,0}+target.predictVelocity*(std::clamp(input.macro.predictionMs,0.,500.)/1000.);
    out.predictionOffset={weakX||pidConfig.maskX?0:extrapolation.x,weakY||pidConfig.maskY?0:extrapolation.y};
    }
    out.followMotion = compensator_.errorRate();
    out.followStateX = compensator_.stateX();
    out.followStateY = compensator_.stateY();
    if (changedTarget) {
        // Frozen second-port switch rule: do not carry old-target I or produce
        // a one-frame D spike from the old target's error.
        pid_.resetIntegral();
        pid_.seedDerivativeAfterPause();
        deadzoneX_.reset(); deadzoneY_.reset();
    }
    if(weakY)out.controlAnchor.y=out.anchor.y;
    if(weakX)out.controlAnchor.x=out.anchor.x;
    Vec2 pidError = out.controlAnchor - input.cross - pendingMotion;
    Vec2 proportionalScale{1,1};
    if constexpr(ballistic){
        double response=ballistic_detail::tuning.responseBudget;
        if(response>0){
            const double age=input.nowUs>input.observationTimeUs&&input.observationTimeUs>0?
                (input.nowUs-input.observationTimeUs)*1e-6:0.;
            const double budget=std::clamp(age+std::max(0.f,pidConfig.motionDelayMs)*.001+.010,.010,.250);
            const double segment=pidConfig.segmentEnabled?pidConfig.segment:3.;
            const auto factor=[&](double kp,double gain,double confidence){
                const double authority=ballistic_detail::tuning.adaptiveResponse?
                    response+(ballistic_detail::tuning.responseCeiling-response)*confidence:response;
                return std::min(1.,authority*input.dtSec*segment/std::max(1e-9,kp*gain*budget));
            };
            proportionalScale={factor(pidConfig.kpX,pidConfig.motionPixelsPerCountX,ballisticResponseConfidence.x),
                               factor(pidConfig.kpY,pidConfig.motionPixelsPerCountY,ballisticResponseConfidence.y)};
            if((!pidConfig.maskX&&proportionalScale.x<.999)||(!pidConfig.maskY&&!weakY&&proportionalScale.y<.999))out.ballisticFlags|=BallisticLead::ResponseLimited;
        }
    }
    if(weakY&&input.cross.y>weakBox.y+weakBox.h)
        pidError.y*=std::clamp(config_.yWeakeningReturnStrength,0.,1.);
    if(weakX&&!weakHoldX)
        pidError.x*=std::clamp(config_.xWeakeningReturnStrength,0.,1.);
    // Judge the same aimpoint the controller pursues, including manual lead and
    // prediction. Holding around the old anchor fights lead at every crossing.
    // Pending sends do not move this visible zone; each side stays in the box.
    const Box& zoneBox = target.observedBox.valid() ? target.observedBox : target.box;
    bool holdX = deadzoneX_.resolve(input.cross.x, out.controlAnchor.x, zoneBox.x, zoneBox.w, motion.x?0:pidConfig.hardDeadzoneX);
    bool holdY = deadzoneY_.resolve(input.cross.y, out.controlAnchor.y, zoneBox.y, zoneBox.h, motion.y?0:pidConfig.hardDeadzoneY);
    if(weakHoldY)holdY=true;
    if(weakHoldX)holdX=true;
    if(input.curveActive){
        const bool pullingX=!pidConfig.maskX&&!holdX&&std::abs(pidError.x)>std::max(1.f,pidConfig.deadzoneX);
        const bool pullingY=!pidConfig.maskY&&!holdY&&std::abs(pidError.y)>std::max(1.f,pidConfig.deadzoneY);
        // Keep PID damping on the curve's lateral axis during a pull. Without
        // this, a horizontal arc loses its return correction inside the Y zone.
        if(pullingX&&!weakHoldY)holdY=false;if(pullingY&&!weakHoldX)holdX=false;
    }
    out.deadzones.softCenter=out.controlAnchor-input.pendingMotionPx;
    if(!pidConfig.skipDeadzone)out.deadzones.softRadius={pidConfig.deadzoneX,pidConfig.deadzoneY};
    out.deadzones.percentX=deadzoneX_.enabled()&&!pidConfig.maskX;
    out.deadzones.percentY=deadzoneY_.enabled()&&!pidConfig.maskY;
    const double zoneLeft=out.deadzones.percentX?deadzoneX_.low():zoneBox.x;
    const double zoneTop=out.deadzones.percentY?deadzoneY_.low():zoneBox.y;
    out.deadzones.percentBounds={zoneLeft,zoneTop,(out.deadzones.percentX?deadzoneX_.high():zoneBox.x+zoneBox.w)-zoneLeft,
        (out.deadzones.percentY?deadzoneY_.high():zoneBox.y+zoneBox.h)-zoneTop};
    out.deadzoneHoldX = holdX;
    out.deadzoneHoldY = holdY;
    runtime::timing::Scope pidTime(runtime::timing::Step::Pid,0,input.captureSequence);
    const RecoveredPidDynamics dynamics{out.filteredCenter - input.cross};
    Vec2 pidFeedforward=velocityFeedforward;
    if(weakY)pidFeedforward.y=0;
    if(weakX)pidFeedforward.x=0;
    const auto step = [&]{
        if constexpr(ballistic)return pid_.update(pidError,pidFeedforward,input.dtSec,holdX,holdY,&dynamics,proportionalScale);
        else return pid_.update(pidError,pidFeedforward,input.dtSec,holdX,holdY,observed?&dynamics:nullptr);
    }();
    pidTime.finish();
    out.counts = step.counts;
    if constexpr(ballistic){
        const double maxFF=(pidConfig.segmentEnabled?pidConfig.segment:3.)/(240.*.91);
        if((!pidConfig.maskX&&!holdX&&pidConfig.feedforwardX>maxFF&&std::abs(pidFeedforward.x)>.01)||
           (!pidConfig.maskY&&!holdY&&pidConfig.feedforwardY>maxFF&&std::abs(pidFeedforward.y)>.01))out.ballisticFlags|=128;
    }
    if(input.macro.smoothing<1||input.macro.speed>0) {
        const double alpha=std::clamp(input.macro.smoothing,0.01,1.);
        macroSmoothed_=macroSmoothed_*(1-alpha)+Vec2{double(out.counts.x),double(out.counts.y)}*alpha;
        Vec2 movement=macroSmoothed_;
        const double limit=input.macro.speed*input.dtSec;
        if(limit>0&&movement.norm()>limit)movement=movement*(limit/movement.norm());
        movement+=macroCarry_;out.counts={int(std::trunc(movement.x)),int(std::trunc(movement.y))};
        macroCarry_=movement-Vec2{double(out.counts.x),double(out.counts.y)};
    } else macroSmoothed_=macroCarry_={};
    // Macro smoothing/carry must not reintroduce movement on a held axis.
    if (holdX) { out.counts.x = 0; macroSmoothed_.x = macroCarry_.x = 0; }
    if (holdY) { out.counts.y = 0; macroSmoothed_.y = macroCarry_.y = 0; }
    if (weakX && !weakHoldX) {
        const double gain = pidConfig.motionPixelsPerCountX;
        const double projected = input.cross.x + input.pendingMotionPx.x;
        if (input.cross.x < weakLeft)
            out.counts.x = std::clamp(out.counts.x, 0, int(std::floor(std::max(0., weakRight-projected)/gain)));
        else
            out.counts.x = std::clamp(out.counts.x, -int(std::floor(std::max(0., projected-weakLeft)/gain)), 0);
    }
    if(weakY&&out.counts.y<0){
        const double available=std::max(0.,input.cross.y-weakBox.y+std::min(0.,input.pendingMotionPx.y));
        out.counts.y=std::max(out.counts.y,-int(std::floor(available/pidConfig.motionPixelsPerCountY)));
    }
    // Use the PID's actual clipping decision, including masks, free-wiggle
    // deadzones and skipped sends. Never reconstruct FF in a second formula.
    compensator_.setSaturation(step.saturation);
    out.derivativeRaw = step.derivativeRaw;
    out.engaged = true;
    return out;
}

template<PidAlgorithm Algorithm>
void RecoveredAimBranch<Algorithm>::reset()
{
    macroRevision_=0;macroLockedId_=-1;macroSmoothed_=macroCarry_={};
    fov_.reset();
    tracker_.reset();
    worldMemory_.reset();
    switchPolicy_.reset();
    previousWorldTargetId_ = -1;worldSwitchedUs_ = 0;
    pid_.reset();
    resetCompensation();
    selectedId_ = -1;
    targetSwitchDelay_.reset();
    ballisticTargetId_=-1;
    ballisticClassId_=-1;
    predictionTargetId_=predictionClassId_=-1;
    recoilWaitingForArrival_ = false;
    yWeakeningActive_ = false;
    xWeakeningActive_ = false;
    selectedClassId_ = -1;
    anchorTargetId_ = -1;
    anchorSampleIndex_ = 0;
    anchorMotion_.reset();regionCycle_.reset();
    selectedBox_ = {};
    selectionMisses_ = 0;
}

template class RecoveredAimBranch<PidAlgorithm::Classic>;
template class RecoveredAimBranch<PidAlgorithm::Observed>;
template class RecoveredAimBranch<PidAlgorithm::PredictiveObserved>;
template class RecoveredAimBranch<PidAlgorithm::ClassicTest>;
template class RecoveredAimBranch<PidAlgorithm::BallisticObserved>;

void RecoveredAimController::setConfig(const ControllerConfig& config,
                                     const RecoveredPidConfig& pid)
{
    const int next = runnablePidAlgorithm(pid.algorithm);
    if (next != algorithm_) {
        // A parked branch must never resume history from an earlier activation.
        reset();
        algorithm_ = next;
    }
    active([&](auto& branch) { branch.setConfig(config, pid); });
}

ControlOutput RecoveredAimController::update(const ControlInput& input)
{
    return active([&](auto& branch) { return branch.update(input); });
}

void RecoveredAimController::reset()
{
    classic_.reset(); observed_.reset(); classicTest_.reset(); ballistic_.reset(); predictive_.reset();
}

void RecoveredAimController::resetCompensation()
{
    active([](auto& branch) { branch.resetCompensation(); });
}

void RecoveredAimController::resetPidAxes(bool x, bool y)
{
    active([&](auto& branch) { branch.resetPidAxes(x, y); });
}

void RecoveredAimController::seedPidDerivativeAfterPause()
{
    active([](auto& branch) { branch.seedPidDerivativeAfterPause(); });
}

} // namespace control
