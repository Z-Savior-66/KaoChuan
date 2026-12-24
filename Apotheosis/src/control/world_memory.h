#pragma once
#include "world_types.h"
#include "recovered_tracker.h"
#include "world_distance_filter.h"
#include <deque>

namespace control {
// Short-lived camera-local target memory. No unobserved box is returned for control.
class WorldMemory {
    struct Observation { int64_t us; uint64_t sequence; Box box; int width, height; };
    struct Entry {
        WorldTarget target;
        int sourceId = -1;
        Vec2 velocity{};
        double depthRank = 0;
        std::deque<Observation> history;
        ImageTransform cameraFromSeen;
        int hits=0;
        WorldDistanceFilter rangeFilter;
        RangeReference rangeReference;
        int rangeBank=-1;
    };
public:
    std::vector<RecoveredTrack> update(const std::vector<RecoveredTrack>& raw,
            const WorldSettings& settings, int bank, const std::string& context,
            int width, int height, int headClass, int bodyClass,
            int64_t observationUs, uint64_t sequence, int64_t nowUs, Vec2 cameraShift,
            const std::shared_ptr<const DepthFrame>& depth, const CameraMotion& cameraMotion = {}) {
        if (context_ != context || (lastUs_ && observationUs < lastUs_)) {
            reset(); context_ = context; bank_ = bank;
        }
        std::erase_if(entries_, [nowUs](const Entry& e) { return nowUs-e.target.lastSeenUs > 1500000; });
        if (settings.mode == 1 && depth && depth->generation != lastDepthGeneration_) {
            for (auto& e : entries_) for (const auto& h : e.history)
                if (h.us == depth->capturedUs && h.sequence == depth->sequence &&
                    h.width == depth->sourceWidth && h.height == depth->sourceHeight) {
                    applyDepth(e, *depth, h.box); break;
                }
            lastDepthGeneration_ = depth->generation;
        }
        std::vector<RecoveredTrack> result;
        if (observationUs <= lastUs_) return result;
        cameraMotion_=cameraMotion;
        if(cameraMotion.cut){entries_.clear();cameraPose_={};++cameraEpoch_;}
        const auto cameraStep=cameraMotion.valid?cameraMotion.transform:ImageTransform::translation(-cameraShift.x,-cameraShift.y);
        cameraPose_=cameraPose_.followedBy(cameraStep);
        for (auto& e : entries_) {
            e.target.observed = false;
            e.cameraFromSeen=e.cameraFromSeen.followedBy(cameraStep);
            if(e.rangeBank!=bank||e.rangeReference!=settings.references[std::clamp(bank,0,2)]){
                e.target.rangeMeters=e.target.rawRangeMeters=-1;e.target.rangeState=1;e.rangeFilter.reset();
            }
        }
        bank_ = bank; width_ = width; height_ = height; sequence_ = sequence;
        // Entity grouping is independent from aim-point fusion. Keep both raw parts
        // for aiming, but publish one person and one identity per geometrically paired head/body.
        struct PartPair { double cost; size_t head, body; };
        std::vector<PartPair> partPairs;
        for (size_t h=0; h<raw.size(); ++h) if (worldPart(settings,raw[h].classId,headClass,bodyClass)==1)
            for (size_t b=0; b<raw.size(); ++b) if (worldPart(settings,raw[b].classId,headClass,bodyClass)==2 &&
                worldPartPair(settings,raw[h].classId,raw[b].classId,headClass,bodyClass)) {
                const double cost=headBodyCost(raw[h].observedBox.valid()?raw[h].observedBox:raw[h].box,
                    raw[b].observedBox.valid()?raw[b].observedBox:raw[b].box);
                if(cost>=0)partPairs.push_back({cost,h,b});
            }
        std::sort(partPairs.begin(),partPairs.end(),[](const auto& a,const auto& b){return a.cost<b.cost;});
        std::vector<int> paired(raw.size(),-1);
        for(const auto& p:partPairs)if(paired[p.head]<0&&paired[p.body]<0){paired[p.head]=int(p.body);paired[p.body]=int(p.head);}
        std::vector<RecoveredTrack> observed;
        std::vector<std::vector<size_t>> members;
        for(size_t i=0;i<raw.size();++i){
            if(paired[i]>=0&&worldPart(settings,raw[i].classId,headClass,bodyClass)==1)continue;
            observed.push_back(raw[i]);members.push_back({i});
            if(paired[i]>=0)members.back().push_back(size_t(paired[i]));
        }
        lastUs_ = observationUs;
        struct Pair { double cost; size_t e, o; };
        std::vector<Pair> pairs;
        for (size_t ei=0; ei<entries_.size(); ++ei) for (size_t oi=0; oi<observed.size(); ++oi) {
            auto& e=entries_[ei]; const auto& o=observed[oi];
            const Box box=o.observedBox.valid()?o.observedBox:o.box;
            const double gap=std::max(0.,double(observationUs-e.target.lastSeenUs)*1e-6);
            // Prefer the same measured part, even when the representative changes
            // from body to head. Use elapsed time since THIS entity was seen.
            Box previous=e.target.box,current=box;bool common=false;
            for(const auto& old:e.target.parts)for(auto index:members[oi])if(old.classId==raw[index].classId){
                const auto measured=raw[index].observedBox.valid()?raw[index].observedBox:raw[index].box;
                if(!common||measured.area()>current.area()){previous=old.box;current=measured;common=true;}
            }
            const bool samePart=e.target.classId==o.classId;
            const bool parts=worldPartPair(settings,e.target.classId,o.classId,headClass,bodyClass);
            if (!common && !samePart && !parts) continue;
            Box moving=previous;
            moving.x+=e.velocity.x*std::min(gap,.25);moving.y+=e.velocity.y*std::min(gap,.25);
            const Box expected=e.cameraFromSeen.mapBox(moving);
            const Box stationary=e.cameraFromSeen.mapBox(previous);
            if(!expected.valid()||!stationary.valid())continue;
            if (!common && parts) {
                const Box& body=worldPart(settings,o.classId,headClass,bodyClass)==2?box:expected;
                const Box& head=worldPart(settings,o.classId,headClass,bodyClass)==1?box:expected;
                const double cost=headBodyCost(head,body);if(cost<0)continue;
                pairs.push_back({.3+cost,ei,oi}); continue;
            }
            const double uncertainty=std::min(gap,.15)*(std::min(e.velocity.norm(),double(std::max(width,height))*1.5)*.25+20.);
            const double radius=std::max(10.,expected.diagonal()*.8)+uncertainty;
            const double predictedDistance=(current.center()-expected.center()).norm();
            const double stationaryDistance=(current.center()-stationary.center()).norm();
            // A stop or reversal must not strand an ID behind an overshot velocity.
            const double distance=std::min(predictedDistance,stationaryDistance+radius*.12);
            const double ratio=std::max(current.area(),stationary.area())/std::max(1.,std::min(current.area(),stationary.area()));
            if (distance>radius || ratio>3.52) continue;
            double cost=distance/radius + .15*std::abs(std::log(ratio)) + std::min(.25,gap*.35);
            if(o.id>=0&&e.sourceId==o.id) cost-=.25;
            if (settings.mode==1 && depth && depth->capturedUs==observationUs &&
                depth->sequence==sequence && nowUs-e.target.depthUs<500000) {
                const auto d=sampleDepth(*depth,box);
                if(d.quality>.65 && e.target.depthQuality>.65 && depth->spread>0) {
                    const double rank=(d.value-depth->median)/depth->spread;
                    // Depth only breaks near-ties after geometric association.
                    cost+=.01*std::min(1.,std::abs(rank-e.depthRank));
                }
            }
            pairs.push_back({cost,ei,oi});
        }
        std::sort(pairs.begin(),pairs.end(),[](const Pair& a,const Pair& b){
            if(a.cost!=b.cost)return a.cost<b.cost;
            if(a.e!=b.e)return a.e<b.e;return a.o<b.o;});
        std::vector<int> assignment(observed.size(),-1);
        std::vector<bool> used(entries_.size(),false);
        for(const auto& p:pairs)if(!used[p.e]&&assignment[p.o]<0){used[p.e]=true;assignment[p.o]=int(p.e);}
        for(size_t oi=0;oi<observed.size();++oi){
            if(assignment[oi]<0){Entry e;e.target.id=nextId_++;entries_.push_back(e);assignment[oi]=int(entries_.size()-1);}
            auto& e=entries_[assignment[oi]]; auto t=observed[oi];
            e.sourceId=t.id;
            const double elapsed=double(observationUs-e.target.lastSeenUs)*1e-6;
            bool measuredVelocity=false;
            if((t.id<0||cameraMotion.valid)&&e.target.lastSeenUs>0&&elapsed>0){
                Box before,after;
                for(const auto& old:e.target.parts)for(auto index:members[oi])if(old.classId==raw[index].classId){
                    const auto b=raw[index].observedBox.valid()?raw[index].observedBox:raw[index].box;
                    if(!after.valid()||b.area()>after.area()){before=old.box;after=b;}
                }
                if(after.valid()){
                    const auto baseline=e.cameraFromSeen.map(before.center());
                    auto velocity=(after.center()-baseline)/std::max(.001,elapsed);
                    const auto oldVelocity=(e.cameraFromSeen.map(before.center()+e.velocity*.01)-baseline)/.01;
                    const double limit=std::max(width,height)*4.;
                    if(velocity.norm()>limit)velocity=velocity*(limit/velocity.norm());
                    const double alpha=std::min(.65,1-std::exp(-elapsed/.055));
                    if(std::isfinite(velocity.x)&&std::isfinite(velocity.y)&&std::isfinite(oldVelocity.x)&&std::isfinite(oldVelocity.y)){
                        e.velocity=oldVelocity*(1-alpha)+velocity*alpha;measuredVelocity=true;
                    }
                }
            }
            if(t.id>=0&&!cameraMotion.valid)e.velocity=t.predictVelocity;
            else if(!measuredVelocity&&e.target.lastSeenUs==0)e.velocity={};
            e.target.classId=t.classId;e.target.box=t.observedBox.valid()?t.observedBox:t.box;
            e.target.confidence=t.confidence;e.target.lastSeenUs=observationUs;e.target.observed=true;
            e.target.projectedBox=e.target.box;e.target.outOfView=false;
            e.target.stable=++e.hits>=2;
            e.cameraFromSeen={};
            e.target.parts.clear();
            for(auto index:members[oi])e.target.parts.push_back({raw[index].classId,raw[index].observedBox.valid()?raw[index].observedBox:raw[index].box});
            measureWorldTarget(e.target,settings,bank,context,height,observationUs,headClass,bodyClass);
            const auto& rangeReference=settings.references[std::clamp(bank,0,2)];
            if(e.rangeBank!=bank||e.rangeReference!=rangeReference){
                e.rangeFilter.reset();e.rangeBank=bank;e.rangeReference=rangeReference;
            }
            if(e.target.rangeMeters>0){
                WorldDistanceFilter::Options options;
                options.deadband=std::clamp(.4/std::max(4.,e.target.box.h),.008,.04);
                e.target.rangeMeters=e.rangeFilter.update(e.target.rangeMeters,observationUs,options);
            }else e.rangeFilter.reset();
            bool hasHead=false,hasBody=false;Box headBox;
            for(const auto& p:e.target.parts){const int part=worldPart(settings,p.classId,headClass,bodyClass);
                if(part==1){hasHead=true;headBox=p.box;}if(part==2)hasBody=true;}
            const bool small=e.target.box.h<=settings.smallTargetHeight ||
                (e.target.inferredPerson&&e.target.box.h<settings.smallTargetHeight*1.2);
            e.target.inferredPerson=settings.inferVirtualPerson&&((hasHead&&!hasBody)||small);
            e.target.inferredBox=e.target.box;
            if(e.target.inferredPerson&&hasHead&&!hasBody){
                const auto& ref=settings.references[std::clamp(bank,0,2)];
                const double ratio=ref.headHeightRatio>0&&ref.bodyHeightRatio>0?ref.headHeightRatio/ref.bodyHeightRatio:settings.headBodyHeightRatio;
                const double bodyHeight=headBox.h/std::clamp(ratio,.05,.7),bodyWidth=std::max(headBox.w*2.2,bodyHeight*.32);
                e.target.inferredBox={headBox.centerX()-bodyWidth*.5,headBox.y,bodyWidth,bodyHeight};
            }
            e.history.push_back({observationUs,sequence,e.target.box,width,height});
            while(!e.history.empty() && (observationUs-e.history.front().us>1500000 || e.history.size()>512))e.history.pop_front();
            if(settings.mode==1 && depth && depth->capturedUs==observationUs && depth->sequence==sequence)
                applyDepth(e,*depth,e.target.box);
            if(nowUs-e.target.depthUs>std::clamp(int64_t(2500000/std::max(1,settings.depthFps)),int64_t(750000),int64_t(1500000)))
                e.target.depthQuality=0;
            // z belongs to the sampled frame. Never divide an old object's depth
            // by the median of a newer, differently composed image.
            const double focal=width/(2*std::tan(std::clamp(settings.horizontalFov,10.,150.)*.008726646259971648));
            e.target.x=(e.target.box.centerX()-width*.5)*e.target.z/focal;
            e.target.y=(e.target.box.centerY()-height*.5)*e.target.z/focal;
            for(auto index:members[oi]){auto part=raw[index];part.id=e.target.id;result.push_back(part);}
        }
        if(entries_.size()>128){
            std::stable_sort(entries_.begin(),entries_.end(),[](const Entry& a,const Entry& b){
                return a.target.lastSeenUs>b.target.lastSeenUs;});entries_.resize(128);
        }
        for(auto& e:entries_)if(!e.target.observed){
            Box predicted=e.target.box;
            const double gap=std::clamp(double(observationUs-e.target.lastSeenUs)*1e-6,0.,.15);
            predicted.x+=e.velocity.x*gap;predicted.y+=e.velocity.y*gap;
            e.target.projectedBox=e.cameraFromSeen.mapBox(predicted);
            const auto& b=e.target.projectedBox;
            e.target.outOfView=!b.valid()||b.x+b.w<0||b.y+b.h<0||b.x>width||b.y>height;
        }
        return result;
    }
    WorldView view(int64_t nowUs,int mode) const {
        WorldView v;v.timeUs=nowUs;v.mode=mode;v.sequence=sequence_;v.capturedUs=lastUs_;
        v.sourceWidth=width_;v.sourceHeight=height_;v.bank=bank_;v.context=context_;
        v.cameraMotion=cameraMotion_;
        v.cameraPose=cameraPose_;v.cameraEpoch=cameraEpoch_;
        for(const auto& e:entries_)v.targets.push_back(e.target);
        return v;
    }
    void reset(){entries_.clear();lastUs_=0;lastDepthGeneration_=0;context_.clear();bank_=-1;cameraMotion_={};cameraPose_={};++cameraEpoch_;}
    void clearDepth(){lastDepthGeneration_=0;for(auto& e:entries_){e.target.depthQuality=0;e.target.depthUs=0;e.target.inverseDepth=0;e.target.x=e.target.y=e.target.z=0;e.depthRank=0;}}
private:
    static void applyDepth(Entry& e,const DepthFrame& frame,const Box& box){
        const auto d=sampleDepth(frame,box);
        if(d.value<=0||d.quality<=.45||frame.median<=0)return;
        e.target.inverseDepth=d.value;e.target.depthQuality=d.quality;e.target.depthUs=frame.capturedUs;
        e.target.z=frame.median/d.value;
        e.depthRank=frame.spread>0?(d.value-frame.median)/frame.spread:0;
    }
    std::vector<Entry> entries_;
    std::string context_;
    int bank_=-1,nextId_=1;
    int64_t lastUs_=0;
    uint64_t lastDepthGeneration_=0;
    uint64_t sequence_=0;
    int width_=0,height_=0;
    CameraMotion cameraMotion_;
    ImageTransform cameraPose_;
    uint64_t cameraEpoch_=1;
};
}
