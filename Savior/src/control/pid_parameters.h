#pragma once
#include "recovered_pid.h"
#include <array>

namespace control {
struct PidParameterField {const char* name;float RecoveredPidConfig::*member;double low,high;};
inline constexpr PidParameterField pidParameterFields[]{
    {"kp_x",&RecoveredPidConfig::kpX,0,50},{"ki_x",&RecoveredPidConfig::kiX,0,10},{"kd_x",&RecoveredPidConfig::kdX,0,10},
    {"kp_y",&RecoveredPidConfig::kpY,0,50},{"ki_y",&RecoveredPidConfig::kiY,0,10},{"kd_y",&RecoveredPidConfig::kdY,0,10},
    {"ff_x",&RecoveredPidConfig::feedforwardX,0,10},{"ff_y",&RecoveredPidConfig::feedforwardY,0,10},
    {"deadzone_x",&RecoveredPidConfig::deadzoneX,0,200},{"deadzone_y",&RecoveredPidConfig::deadzoneY,0,200},
    {"hard_deadzone_x_percent",&RecoveredPidConfig::hardDeadzoneX,0,100},{"hard_deadzone_y_percent",&RecoveredPidConfig::hardDeadzoneY,0,100},
    {"follow_x",&RecoveredPidConfig::followX,0,50},{"follow_y",&RecoveredPidConfig::followY,0,50},
    {"lead_half_box",&RecoveredPidConfig::leadHalfBox,0,kMaxLeadHalfBox},
    {"ballistic_strength",&RecoveredPidConfig::ballisticStrength,0,5},
    {"ballistic_max_time_ms",&RecoveredPidConfig::ballisticMaxTimeMs,0,2000},
    {"ballistic_max_offset_percent",&RecoveredPidConfig::ballisticMaxOffsetPercent,0,100},
    {"ballistic_strength_y",&RecoveredPidConfig::ballisticStrengthY,0,5},
    {"ballistic_max_time_ms_y",&RecoveredPidConfig::ballisticMaxTimeMsY,0,2000},
    {"ballistic_max_offset_percent_y",&RecoveredPidConfig::ballisticMaxOffsetPercentY,0,100},
    {"ballistic_revision",&RecoveredPidConfig::ballisticRevision,2,2},
    {"motion_pixels_per_count_x",&RecoveredPidConfig::motionPixelsPerCountX,.02,20},
    {"motion_pixels_per_count_y",&RecoveredPidConfig::motionPixelsPerCountY,.02,20},
    {"motion_delay_ms",&RecoveredPidConfig::motionDelayMs,-1,200},
    {"max_pixel",&RecoveredPidConfig::smoothMaxPixel,0,1000},{"segment",&RecoveredPidConfig::segment,1,10},
};
struct PidParameterBank {
    std::array<RecoveredPidConfig,kPidAlgorithmCount> algorithms{};
    bool initialized=false;
    void seed(const RecoveredPidConfig& active) {
        if(initialized)return;
        const int srcAlgo = cleanPidAlgorithm(active.algorithm);
        const bool srcHasObservedLead = (srcAlgo == int(PidAlgorithm::Observed) ||
                                         srcAlgo == int(PidAlgorithm::PredictiveObserved));
        for(int i=0;i<kPidAlgorithmCount;++i){
            algorithms[i]=simpleBallisticProfile(active);
            algorithms[i].algorithm=i;
            if (srcHasObservedLead && (i == int(PidAlgorithm::Classic) || i == int(PidAlgorithm::ClassicTest))) {
                algorithms[i].leadHalfBox = 0.0f;
            }
            enforceBallisticGains(algorithms[i]);
        }
        initialized=true;
    }
    void remember(const RecoveredPidConfig& active) {seed(active);algorithms[cleanPidAlgorithm(active.algorithm)]=simpleBallisticProfile(active);enforceBallisticGains(algorithms[cleanPidAlgorithm(active.algorithm)]);}
    RecoveredPidConfig select(const RecoveredPidConfig& active,int algorithm) {
        remember(active);const int index=cleanPidAlgorithm(algorithm);
        auto result=algorithms[index];result.algorithm=index;enforceBallisticGains(result);return result;
    }
};
}
