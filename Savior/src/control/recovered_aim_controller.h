#pragma once
#include "target_switch_delay.h"

#include "controller_contract.h"
#include "follow_compensator.h"
#include "dynamic_fov.h"
#include "recovered_pid.h"
#include "recovered_tracker.h"
#include "smith_lead.h"
#include "lead_error_builder.h"
#include "target_velocity_observer.h"
#include "manual_lead_motion.h"
#include "manual_lead_transition.h"
#include "observed_smith_lead.h"
#include "box_deadzone.h"
#include "world_memory.h"
#include "target_switch_policy.h"
#include "ballistic_lead.h"
#include "ballistic_pid.h"
#include "ballistic_follow.h"
#include "observed_prediction.h"
#include <type_traits>

namespace control {

// Each specialization owns a complete control chain. Shared implementation
// does not share target IDs, tracking history, observers, PID or compensation.
template<PidAlgorithm Algorithm>
class RecoveredAimBranch
{
public:
    void setConfig(const ControllerConfig& config, const RecoveredPidConfig& pid);
    ControlOutput update(const ControlInput& input);
    void reset();
    void resetCompensation(bool keepBallistic=false,bool keepForecast=false,bool keepPrediction=false) {
        // Only the ballistic branch opts into brief same-target gap retention.
        if(!keepBallistic)compensator_.reset();
        smithLead_.reset();leadError_.reset();resetObserved(keepBallistic||keepForecast,keepPrediction);
        macroSmoothed_=macroCarry_={};deadzoneX_.reset();deadzoneY_.reset();
    }
    void resetPidAxes(bool x, bool y) { pid_.resetAxes(x, y); }
    void seedPidDerivativeAfterPause() { pid_.seedDerivativeAfterPause(); }

private:
    friend struct ControllerIsolationProbe;
    void resetObserved(bool keepBallistic=false,bool keepPrediction=false) { observedVelocity_.reset(); observedLeadMotion_.reset(); observedLead_.reset(); if(!keepPrediction)observedPrediction_.reset(); observedSmith_.reset(); if(!keepBallistic)ballisticLead_.reset(); }
    ControllerConfig config_{};
    RecoveredDualTracker tracker_;
    WorldMemory worldMemory_;
    TargetSwitchPolicy switchPolicy_;
    int previousWorldTargetId_ = -1;
    int64_t worldSwitchedUs_ = 0;
    std::conditional_t<Algorithm==PidAlgorithm::BallisticObserved,BallisticPid,RecoveredPid> pid_;
    std::conditional_t<Algorithm==PidAlgorithm::BallisticObserved,BallisticFollowCompensator,FollowCompensator> compensator_;
    SmithLead smithLead_;
    LeadErrorBuilder leadError_;
    TargetVelocityObserver observedVelocity_;
    ManualLeadMotion observedLeadMotion_;
    ManualLeadTransition observedLead_;
    ObservedPrediction observedPrediction_;
    int predictionTargetId_=-1,predictionClassId_=-1;
    ObservedSmithLead observedSmith_;
    BallisticLead ballisticLead_;
    int ballisticTargetId_=-1,ballisticClassId_=-1;
    BoxAxisDeadzone deadzoneX_, deadzoneY_;
    DynamicFov fov_;
    int selectedId_ = -1;
    TargetSwitchDelay targetSwitchDelay_;
    bool recoilWaitingForArrival_ = false;
    bool yWeakeningActive_ = false;
    bool xWeakeningActive_ = false;
    int selectedClassId_ = -1;
    // Keep the random X/Y sample for this target, including brief missed
    // detections that the tracker can associate back to the same ID.
    int anchorTargetId_ = -1;
    uint64_t anchorSampleIndex_ = 0;
    AimPointMotion anchorMotion_;
    AimRegionCycle regionCycle_;
    Box selectedBox_{};
    int selectionMisses_ = 0;
    uint64_t macroRevision_ = 0;
    int macroLockedId_ = -1;
    Vec2 macroSmoothed_{}, macroCarry_{};
};

class RecoveredAimController
{
public:
    void setConfig(const ControllerConfig& config, const RecoveredPidConfig& pid);
    ControlOutput update(const ControlInput& input);
    void reset();
    void resetCompensation();
    void resetPidAxes(bool x, bool y);
    void seedPidDerivativeAfterPause();
    int algorithm() const { return algorithm_; }

private:
    friend struct ControllerIsolationProbe;
    template<class Action> decltype(auto) active(Action&& action) {
        switch (algorithm_) {
        case int(PidAlgorithm::PredictiveObserved): return action(predictive_);
        case int(PidAlgorithm::Observed): return action(observed_);
        case int(PidAlgorithm::ClassicTest): return action(classicTest_);
        case int(PidAlgorithm::BallisticObserved): return action(ballistic_);
        default: return action(classic_);
        }
    }
    RecoveredAimBranch<PidAlgorithm::Classic> classic_;
    RecoveredAimBranch<PidAlgorithm::Observed> observed_;
    RecoveredAimBranch<PidAlgorithm::PredictiveObserved> predictive_;
    RecoveredAimBranch<PidAlgorithm::ClassicTest> classicTest_;
    RecoveredAimBranch<PidAlgorithm::BallisticObserved> ballistic_;
    int algorithm_ = int(PidAlgorithm::ClassicTest);
};

} // namespace control
