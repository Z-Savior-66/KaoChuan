#include "world_state.h"
#include "config/config.h"
#include "control/world_memory.h"
#include "control/recovered_pid.h"
#include "inference_geometry.h"
#include <array>
#include <atomic>
#include <deque>
#include <mutex>
#include <sstream>
namespace runtime {
namespace {
struct WorldBranch {
    control::WorldView view;
    control::WorldMemory memory;
    std::deque<std::shared_ptr<const control::WorldView>> observations;
    control::WorldSettings previousSettings;
};
std::mutex mutex;
std::array<WorldBranch,control::kPidAlgorithmCount> branches;
int activeAlgorithm=0;
WorldBranch& activeWorld(){return branches[activeAlgorithm];}
std::atomic<int> controlBank{-1};
void copyDecision(control::WorldView& into,const control::WorldView& from){
    into.lockedId=from.lockedId;into.challengerId=from.challengerId;
    into.confirmRemainingMs=from.confirmRemainingMs;into.graceRemainingMs=from.graceRemainingMs;
    into.reason=from.reason;into.previousTargetId=from.previousTargetId;into.switchedUs=from.switchedUs;
    for(auto& t:into.targets)t.locked=t.id==into.lockedId;
}
}
std::string worldContextKey(const Config& c){
    std::ostringstream s;
    s<<c.ai_model<<'|'<<c.detection_resolution<<'|'<<c.capture_source<<'|'<<c.capture_device
     <<'|'<<c.capture_width<<'x'<<c.capture_height<<'|'<<c.capture_stream_url<<'|'
     <<c.capture_ndi_source<<'|'<<c.capture_dxgi_output;
    if(c.capture_source=="wgc")s<<'|'<<c.capture_wgc_target;
    if(c.capture_source=="l2")s<<'|'<<c.capture_l2_device;
    if(c.adaptive_inference_size){
        s<<"|adaptive=4:3";
        if(detectionSize(c.detection_resolution,true).height!=c.detection_resolution*3/4)s<<"|stride32";
    }
    return s.str();
}
void migrateAdaptiveCropReferences(Config& c) {
    if(!c.adaptive_inference_size)return;
    const int previousHeight=c.detection_resolution*3/4;
    const int height=detectionSize(c.detection_resolution,true).height;
    if(previousHeight==height)return;
    const auto context=worldContextKey(c);
    const auto previousContext=context.substr(0,context.size()-std::string("|stride32").size());
    for(auto& ref:c.world.references)if(ref.valid()&&ref.context==previousContext){
        const double ratio=double(previousHeight)/height;
        ref.heightRatio*=ratio;ref.headHeightRatio*=ratio;ref.bodyHeightRatio*=ratio;
        ref.context=context;
    }
}
void setAdaptiveInferenceSize(Config& c, bool enabled) {
    migrateAdaptiveCropReferences(c);
    if(c.adaptive_inference_size==enabled)return;
    const auto previousContext=worldContextKey(c);
    const int previousHeight=detectionSize(c.detection_resolution,c.adaptive_inference_size).height;
    c.adaptive_inference_size=enabled;
    const auto nextContext=worldContextKey(c);
    const double ratio=double(previousHeight)/detectionSize(c.detection_resolution,enabled).height;
    for(auto& ref:c.world.references)if(ref.valid()&&ref.context==previousContext){
        ref.heightRatio*=ratio;ref.headHeightRatio*=ratio;ref.bodyHeightRatio*=ratio;
        ref.context=nextContext;
    }
    migrateAdaptiveCropReferences(c);
}
control::WorldSettings worldSettingsFor(const Config& c){
    auto settings=c.world;
    if(settings.combatHeadClass<0)settings.combatHeadClass=c.head_body_head_class_id;
    if(settings.combatBodyClass<0)settings.combatBodyClass=c.head_body_body_class_id;
    return settings;
}
void observeWorld(const std::vector<control::Candidate>& candidates,const control::WorldSettings& settings,
                  const std::string& context,int width,int height,uint64_t sequence,
                  int64_t capturedUs,int64_t nowUs,const std::shared_ptr<const control::DepthFrame>& depth){
    std::lock_guard lock(mutex);
    auto& branch=activeWorld();
    auto& memory=branch.memory;auto& view=branch.view;
    auto& observations=branch.observations;auto& previousSettings=branch.previousSettings;
    if(!settings.enabled){memory.reset();view={};observations.clear();return;}
    if(previousSettings.trainingHeadClass!=settings.trainingHeadClass || previousSettings.trainingBodyClass!=settings.trainingBodyClass ||
       previousSettings.combatHeadClass!=settings.combatHeadClass || previousSettings.combatBodyClass!=settings.combatBodyClass){memory.reset();observations.clear();view={};}
    else if(previousSettings.depthModel!=settings.depthModel||previousSettings.mode!=settings.mode||
            previousSettings.depthWidth!=settings.depthWidth||previousSettings.depthHeight!=settings.depthHeight)memory.clearDepth();
    previousSettings=settings;
    std::vector<control::RecoveredTrack> tracks;
    for(const auto& c:candidates)if(c.box.valid()){
        control::RecoveredTrack t;t.box=t.observedBox=c.box;t.classId=c.classId;t.confidence=c.confidence;tracks.push_back(t);
    }
    const int selectedBank=controlBank.load();
    const int bank=selectedBank>=0?selectedBank:settings.previewBank;
    // No background camera observation: publish detected targets without
    // waiting for image readback or optical flow.
    memory.update(tracks,settings,bank,context,width,height,-1,-1,capturedUs,sequence,nowUs,{},depth);
    auto next=memory.view(nowUs,settings.mode);
    copyDecision(next,view);
    if(next.reason.empty())next.reason="持续检测中 · 未激活瞄准热键";
    view=std::move(next);observations.push_back(std::make_shared<const control::WorldView>(view));
    while(observations.size()>16)observations.pop_front();
}
std::shared_ptr<const control::WorldView> readWorldObservation(uint64_t sequence,int64_t capturedUs){
    std::lock_guard lock(mutex);
    const auto& observations=activeWorld().observations;
    for(auto it=observations.rbegin();it!=observations.rend();++it)
        if((*it)->sequence==sequence&&(*it)->capturedUs==capturedUs)return *it;
    return {};
}
void publishWorldDecision(const control::WorldView& decision){std::lock_guard lock(mutex);copyDecision(activeWorld().view,decision);}
void clearWorldSelection(){
    controlBank=-1;std::lock_guard lock(mutex);control::WorldView empty;
    empty.reason="持续检测中 · 未激活瞄准热键";copyDecision(activeWorld().view,empty);
}
void setWorldControlBank(int bank){controlBank=std::clamp(bank,0,2);}
void setWorldControlAlgorithm(int algorithm){
    std::lock_guard lock(mutex);
    const int next=control::cleanPidAlgorithm(algorithm);
    if(next==activeAlgorithm)return;
    // Restart identity/association history on either side of a mode change.
    // Inactive branches never consume detections or retain a parked decision.
    for(auto& branch:branches)branch=WorldBranch{};
    activeAlgorithm=next;
}
void publishWorldView(control::WorldView value){
    std::lock_guard lock(mutex);auto& branch=activeWorld();
    if(value.timeUs==0){branch.memory.reset();branch.observations.clear();controlBank=-1;}branch.view=std::move(value);
}
control::WorldView readWorldView(){std::lock_guard lock(mutex);return activeWorld().view;}
}
