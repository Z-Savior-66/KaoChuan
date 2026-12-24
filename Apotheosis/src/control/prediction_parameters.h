#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace control {
inline constexpr float kMaxPredictionStrength=100.f;
inline constexpr std::array<int,6> predictionMagnifications{1,2,3,4,6,8};
inline constexpr int activePredictionScopes=4;
struct PredictionParameters {
    float mode=1,trigger=0,smoothing=50,response=50,nearReduction=0;
    float revision=1;
    std::array<float,6> enabled{1,1,1,1,1,1},nearEnabled{1,1,1,1,1,1};
    std::array<float,6> scopeSmoothing{50,50,50,50,50,50},scopeResponse{50,50,50,50,50,50};
    // Archived for older profiles; near and far now share the selected optic dynamics.
    std::array<float,6> nearSmoothing{50,50,50,50,50,50},nearResponse{50,50,50,50,50,50},scopeReduction{};
    // -1 inherits the original horizontal strength until explicitly edited.
    std::array<float,6> x{-1,-1,-1,-1,-1,-1},y{};
    std::array<float,6> nearSize{},farSize{};
    std::array<float,6> nearClass{-1,-1,-1,-1,-1,-1},farClass{-1,-1,-1,-1,-1,-1};
    bool operator==(const PredictionParameters&) const = default;
};
template<class Parameters,class Action>
void predictionFields(Parameters& p,Action&& action) {
    action(std::string("mode"),p.mode,0.,2.);
    action(std::string("trigger"),p.trigger,0.,3.);
    action(std::string("smoothing"),p.smoothing,0.,100.);
    action(std::string("response"),p.response,0.,100.);
    action(std::string("near_reduction"),p.nearReduction,0.,100.);
    action(std::string("revision"),p.revision,1.,2.);
    for(int i=0;i<6;++i){
        const auto suffix=std::to_string(predictionMagnifications[i]);
        action("enabled_"+suffix,p.enabled[i],0.,1.);
        action("near_enabled_"+suffix,p.nearEnabled[i],0.,1.);
        action("smoothing_"+suffix,p.scopeSmoothing[i],0.,100.);
        action("response_"+suffix,p.scopeResponse[i],0.,100.);
        action("near_smoothing_"+suffix,p.nearSmoothing[i],0.,100.);
        action("near_response_"+suffix,p.nearResponse[i],0.,100.);
        action("near_reduction_"+suffix,p.scopeReduction[i],0.,100.);
        action("x_"+suffix,p.x[i],-1.,double(kMaxPredictionStrength));
        action("y_"+suffix,p.y[i],0.,double(kMaxPredictionStrength));
        action("near_size_"+suffix,p.nearSize[i],0.,100.);
        action("far_size_"+suffix,p.farSize[i],0.,100.);
        action("near_class_"+suffix,p.nearClass[i],-1.,16777215.);
        action("far_class_"+suffix,p.farClass[i],-1.,16777215.);
    }
}
inline bool predictionIntegerField(const std::string& name){
    return name=="mode"||name=="trigger"||name=="revision"||name.rfind("enabled_",0)==0||name.rfind("near_enabled_",0)==0||name.rfind("near_class_",0)==0||name.rfind("far_class_",0)==0;
}
inline void upgradePrediction(PredictionParameters& p){
    if(p.revision>=2)return;
    p.scopeSmoothing.fill(p.smoothing);p.nearSmoothing.fill(p.smoothing);
    p.scopeResponse.fill(p.response);p.nearResponse.fill(p.response);p.scopeReduction.fill(p.nearReduction);p.revision=2;
}
inline double predictionNumber(double value,double fallback,double lo,double hi){
    return std::isfinite(value)?std::clamp(value,lo,hi):fallback;
}
inline bool predictionTriggered(const PredictionParameters& p,int index,bool ads,bool fire){
    const int mode=int(predictionNumber(p.mode,0,0,2));
    const int trigger=int(predictionNumber(p.trigger,0,0,3));
    return mode!=0 && !(mode==2&&index==0) &&
        (trigger==0||(trigger==1&&ads)||(trigger==2&&fire)||(trigger==3&&(ads||fire)));
}
}
