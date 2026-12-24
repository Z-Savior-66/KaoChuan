#pragma once
#include "control/world_types.h"
#include "control/world_distance_filter.h"
#include <string>
#include <vector>

// Presentation only. Raw detection boxes and controller output are never filtered here.
struct WorldScenePose {
    control::WorldTarget target;
    double x=0,z=2,opacity=1;
};
class WorldSceneMotion {
    struct State {
        control::WorldTarget target;
        double u=0,goalU=0,z=2,goalZ=2,range=-1,goalRange=-1;
        double metricScale=1;
        control::WorldDistanceFilter sceneDepth;
        double pixelY=0;
        int64_t seenUs=0,depthUs=-1,witnessUs=-1,recoverUntilUs=0;
        int source=0,witnessSource=-1;
        bool depthAnchor=false,lost=false;
    };
public:
    std::vector<WorldScenePose> advance(const control::WorldView& view,
            const control::WorldSettings& settings,bool depthFresh,int width,int height,int64_t nowUs){
        if(!settings.enabled){reset();return {};}
        if(context_!=view.context||mode_!=settings.mode||width_!=width||height_!=height){
            reset();context_=view.context;mode_=settings.mode;width_=width;height_=height;
        }
        const double dt=lastUs_>0&&nowUs>lastUs_?std::min(.12,(nowUs-lastUs_)*1e-6):0;
        lastUs_=nowUs;
        const int64_t frameKey=view.capturedUs>0?view.capturedUs:view.timeUs;
        const bool newCameraFrame=frameKey>cameraFrameUs_;
        control::ImageTransform cameraStep;bool cameraAligned=false;
        if(newCameraFrame){
            if(view.cameraEpoch>0){
                control::ImageTransform inverse;
                if(cameraEpoch_==view.cameraEpoch&&cameraPose_.inverse(inverse)){
                    cameraStep=inverse.followedBy(view.cameraPose);cameraAligned=true;
                }
                cameraPose_=view.cameraPose;cameraEpoch_=view.cameraEpoch;
            }else if(view.cameraMotion.valid){cameraStep=view.cameraMotion.transform;cameraAligned=true;}
            cameraFrameUs_=frameKey;
        }
        const double focal=std::max(1,width)/(2*std::tan(std::clamp(settings.horizontalFov,10.,150.)*.008726646259971648));
        const auto& reference=settings.references[std::clamp(view.bank,0,2)];
        const double maxRange=reference.valid()?reference.meters:200.;
        std::erase_if(states_,[&](const auto& s){
            return nowUs-s.target.lastSeenUs>=1500000||std::none_of(view.targets.begin(),view.targets.end(),[&](const auto& t){return t.id==s.target.id;});
        });
        std::vector<WorldScenePose> result;
        for(const auto& t:view.targets){
            if(nowUs-t.lastSeenUs>=1500000)continue;
            if(!t.stable&&t.id!=view.lockedId)continue;
            auto it=std::find_if(states_.begin(),states_.end(),[&](const auto& s){return s.target.id==t.id;});
            const bool born=it==states_.end();
            if(born){State s;s.target=t;states_.push_back(s);it=states_.end()-1;}
            auto& s=*it;
            if(!born&&cameraAligned){
                const auto point=cameraStep.map({s.u*focal+width*.5,s.pixelY});
                const auto goal=cameraStep.map({s.goalU*focal+width*.5,s.pixelY});
                if(std::isfinite(point.x)&&std::isfinite(point.y)&&std::isfinite(goal.x)){
                    s.u=(point.x-width*.5)/focal;s.goalU=(goal.x-width*.5)/focal;s.pixelY=point.y;
                }
            }
            const bool newObservation=born||t.lastSeenUs>s.seenUs;
            const bool newDepth=t.depthUs>s.depthUs;
            const bool lost=!t.observed;
            if(s.lost&&!lost)s.recoverUntilUs=nowUs+200000;
            // Camera motion also moves temporarily unseen entities. Their depth
            // and range remain the last measured values; only screen geometry coasts.
            if(lost&&!born){
                s.goalU=t.projectedBox.valid()?(t.projectedBox.centerX()-width*.5)/focal:s.u;
                s.goalZ=s.z;s.goalRange=s.range;
            }
            if((!lost||born)&&(newObservation||newDepth||s.source==0)){
                const auto& visibleBox=lost&&t.projectedBox.valid()?t.projectedBox:t.box;
                const double u=(visibleBox.centerX()-width*.5)/focal;
                const double metric=t.rangeMeters>0?std::clamp(t.rangeMeters/maxRange*4.,.4,8.):-1;
                const bool validDepth=settings.mode==1&&depthFresh&&t.depthQuality>.5&&std::isfinite(t.z)&&t.z>0&&
                    (t.depthUs<=0||(nowUs>=t.depthUs&&nowUs-t.depthUs<1500000));
                double z=s.z;int source=0;
                if(validDepth){
                    z=std::clamp(t.z*2.,.25,8.);source=2;
                }else if(metric>0){
                    z=std::clamp(metric*(settings.mode==1&&s.depthAnchor?s.metricScale:1.),.25,8.);source=1;
                }else{
                    double apparentHeight=visibleBox.h;
                    if(control::worldPart(settings,t.classId)==1)apparentHeight/=std::clamp(settings.headBodyHeightRatio,.05,.7);
                    z=std::clamp(height*.20/std::max(4.0,apparentHeight),.4,8.);source=3;
                }
                s.pixelY=visibleBox.centerY();
                s.goalU=u;s.goalRange=t.rangeMeters;
                if(source>0){
                    const int64_t witness=source==2?t.depthUs:t.lastSeenUs;
                    const bool freshWitness=source!=s.witnessSource||witness>s.witnessUs;
                    if(freshWitness){
                        control::WorldDistanceFilter::Options options;
                        options.tau=.35;options.absoluteRate=0;options.relativeRate=.40;
                        s.goalZ=s.sceneDepth.update(z,nowUs,options);
                    }
                    if(freshWitness){s.witnessUs=witness;s.witnessSource=source;}
                }
                if(born){s.u=u;s.z=s.goalZ;s.range=t.rangeMeters;s.seenUs=t.lastSeenUs;}
                // An unconfirmed depth spike must not contaminate the fallback scale.
                if(validDepth&&metric>0&&(born||newDepth)&&!s.sceneDepth.pending()){
                    const double scale=s.goalZ/metric;
                    s.metricScale=s.depthAnchor?s.metricScale*.75+scale*.25:scale;s.depthAnchor=true;
                }
                s.source=source;s.depthUs=std::max(s.depthUs,t.depthUs);s.seenUs=std::max(s.seenUs,t.lastSeenUs);
            }
            if((!lost||t.projectedBox.valid())&&dt>0){
                const double tau=nowUs<s.recoverUntilUs?.14:std::abs(s.goalU-s.u)>.04?.04:.10;
                s.u+=(s.goalU-s.u)*(1-std::exp(-dt/tau));
                double step=(std::log(s.goalZ)-std::log(s.z))*(1-std::exp(-dt/.22));
                step=std::clamp(step,-3*dt,3*dt);s.z*=std::exp(step);
                if(s.goalRange>0){
                    if(s.range<=0)s.range=s.goalRange;
                    else s.range*=std::exp((std::log(s.goalRange)-std::log(s.range))*(1-std::exp(-dt/.22)));
                }
            }
            s.lost=lost;s.target=t;
            const double age=std::max(0.,double(nowUs-t.lastSeenUs)*1e-6);
            if(lost&&(t.outOfView||age>=.45))continue;
            WorldScenePose pose;pose.target=t;pose.x=s.u*s.z;pose.z=s.z;
            pose.target.rangeMeters=s.goalRange>0?s.range:-1;
            pose.opacity=lost?.65*std::clamp(1.-age/.45,0.,1.):1.;result.push_back(std::move(pose));
        }
        return result;
    }
    void reset(){states_.clear();context_.clear();mode_=-1;width_=height_=0;lastUs_=cameraFrameUs_=0;cameraEpoch_=0;cameraPose_={};}
private:
    std::vector<State> states_;
    std::string context_;
    int mode_=-1,width_=0,height_=0;
    int64_t lastUs_=0;
    int64_t cameraFrameUs_=0;
    uint64_t cameraEpoch_=0;
    control::ImageTransform cameraPose_;
};
