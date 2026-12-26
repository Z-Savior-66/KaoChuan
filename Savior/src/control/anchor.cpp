#include "anchor.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace control {

namespace {

inline uint64_t mix64(uint64_t x)
{
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdULL;
    x ^= x >> 33;
    x *= 0xc4ceb9fe1a85ec53ULL;
    x ^= x >> 33;
    return x;
}

inline double unitRandom(uint64_t seed)
{
    return static_cast<double>(mix64(seed) >> 11) * (1.0 / 9007199254740992.0);
}

std::optional<AimRegion> selectRegion(const AimPointConfig& cfg, uint64_t seed)
{
    if(!cfg.regionsEnabled || cfg.regions.empty()) return {};
    double total=0;for(const auto& r:cfg.regions)total+=cleanAimRegion(r).weight;
    if(!(total>0))return {};
    double pick=unitRandom(seed^0xA25B07A9ULL)*total;
    for(auto r:cfg.regions){r=cleanAimRegion(r);if(r.weight<=0)continue;
        if(pick<r.weight)return r;pick-=r.weight;}
    return cleanAimRegion(cfg.regions.back());
}

struct MotionDomain {
    Vec2 low{}, high{}, center{};
    double radius=0;
    bool disk=false;
    Vec2 encode(Vec2 p) const {
        if(disk)return radius>0?(p-center)/radius:Vec2{};
        return {high.x>low.x?std::clamp((p.x-low.x)/(high.x-low.x),0.,1.):.5,
                high.y>low.y?std::clamp((p.y-low.y)/(high.y-low.y),0.,1.):.5};
    }
    Vec2 decode(Vec2 p) const {
        return disk?center+p*radius:Vec2{low.x+(high.x-low.x)*p.x,low.y+(high.y-low.y)*p.y};
    }
};
MotionDomain motionDomain(Vec2 base,Vec2 center,const Box& box,const AimPointConfig& cfg,uint64_t seed,int mode)
{
    MotionDomain d;
    const auto region=selectRegion(cfg,seed);
    if(region){
        d.center={center.x+(region->x-.5)*box.w,center.y+(.5-region->y)*box.h};
        d.radius=region->radius*std::min(box.w,box.h);d.disk=mode==3;
        double xRadius=d.radius,yRadius=d.radius;
        if(mode==1){const double dx=base.x-d.center.x;yRadius=std::sqrt(std::max(0.,d.radius*d.radius-dx*dx));}
        if(mode==2){const double dy=base.y-d.center.y;xRadius=std::sqrt(std::max(0.,d.radius*d.radius-dy*dy));}
        d.low={std::max(center.x-box.w*.5,d.center.x-xRadius),std::max(center.y-box.h*.5,d.center.y-yRadius)};
        d.high={std::min(center.x+box.w*.5,d.center.x+xRadius),std::min(center.y+box.h*.5,d.center.y+yRadius)};
    } else {
        const auto bound=[](double value){return std::isfinite(value)?std::clamp(value,0.,1.):.5;};
        const double x0=bound(cfg.xOffset),x1=bound(cfg.xOffsetMax);
        const double y0=std::isfinite(cfg.yOffset)?std::clamp(cfg.yOffset,-1.,3.):.5;
        const double y1=std::isfinite(cfg.yOffsetMax)?std::clamp(cfg.yOffsetMax,-1.,3.):.5;
        d.low={center.x+(std::min(x0,x1)-.5)*box.w,center.y+(.5-std::max(y0,y1))*box.h};
        d.high={center.x+(std::max(x0,x1)-.5)*box.w,center.y+(.5-std::min(y0,y1))*box.h};
        if(cfg.pixelX){const auto a=cleanAimPixelOffset(cfg.pixelXMin),b=cleanAimPixelOffset(cfg.pixelXMax);d.low.x=center.x+std::min(a,b);d.high.x=center.x+std::max(a,b);}
        if(cfg.pixelY){const auto a=cleanAimPixelOffset(cfg.pixelYMin),b=cleanAimPixelOffset(cfg.pixelYMax);d.low.y=center.y-std::max(a,b);d.high.y=center.y-std::min(a,b);}
    }
    return d;
}

}

void AimPointMotion::nextLeg()
{
    from_=current_;++leg_;
    const uint64_t salt=seed_+leg_*0xD6E8FEB86659FD93ULL;
    to_=current_;
    if(disk_){
        to_={};
        for(int attempt=0;attempt<32;++attempt){
            const uint64_t candidateSeed=salt+attempt*0x9E3779B97F4A7C15ULL;
            const double angle=unitRandom(candidateSeed^0x5B91ULL)*6.283185307179586;
            const double radius=std::sqrt(unitRandom(candidateSeed^0xAD47ULL));
            const Vec2 candidate{radius*std::cos(angle),radius*std::sin(angle)};
            if(candidate.x>=diskLow_.x&&candidate.x<=diskHigh_.x&&candidate.y>=diskLow_.y&&candidate.y<=diskHigh_.y){to_=candidate;break;}
        }
    }else{
        if(mode_&2)to_.x=unitRandom(salt^0x5B91ULL);
        if(mode_&1)to_.y=unitRandom(salt^0xAD47ULL);
    }
    const auto delta=to_-from_;
    const double distance=disk_?delta.norm()*.5:std::max(std::abs(delta.x),std::abs(delta.y));
    duration_=std::max(.35,1.875*distance/speed_);elapsed_=0;
}

AimPointMotionResult AimPointMotion::update(Vec2 base,Vec2 center,const Box& box,
    const AimPointConfig& cfg,uint64_t sampleIndex,double dtSec)
{
    const int mode=cleanAimMotionMode(cfg.motionMode);
    AimPointMotionResult result{base};
    if(!mode || !box.valid()){reset();return result;}
    const uint64_t seed=(cfg.randomSeed?cfg.randomSeed:0x9E3779B97F4A7C15ULL)+sampleIndex*0xBF58476D1CE4E5B9ULL;
    const auto domain=motionDomain(base,center,box,cfg,seed,mode);
    result.x=(mode&2) && domain.high.x-domain.low.x>1e-9;
    result.y=(mode&1) && domain.high.y-domain.low.y>1e-9;
    if(!result.x&&!result.y){reset();return result;}
    const double speed=cleanAimMotionSpeed(cfg.motionSpeedPercent)*.01;
    const bool fresh=!ready_ || mode_!=mode || seed_!=seed || disk_!=domain.disk;
    if(fresh){
        reset();ready_=true;mode_=mode;seed_=seed;disk_=domain.disk;speed_=speed;
        if(disk_){diskLow_=(domain.low-domain.center)/domain.radius;diskHigh_=(domain.high-domain.center)/domain.radius;}
        current_=domain.encode(base);
        if(disk_&&current_.norm()>1)current_=current_/current_.norm();
        nextLeg();
    }else{
        if(disk_){diskLow_=(domain.low-domain.center)/domain.radius;diskHigh_=(domain.high-domain.center)/domain.radius;}
        if(speed_!=speed){speed_=speed;nextLeg();}
        else if(!paused_ && std::isfinite(dtSec) && dtSec>0){
            double remaining=std::min(dtSec,.25);
            while(remaining>0){
                const double step=std::min(remaining,duration_-elapsed_);
                elapsed_+=step;remaining-=step;
                const double t=std::clamp(elapsed_/duration_,0.,1.);
                const double ease=t*t*t*(10+t*(-15+6*t));
                current_=from_+(to_-from_)*ease;
                if(elapsed_>=duration_){current_=to_;nextLeg();}
            }
        }
    }
    paused_=false;
    const auto moved=domain.decode(current_);
    if(result.x)result.point.x=cfg.pixelX&&!selectRegion(cfg,seed)?std::clamp(moved.x,domain.low.x,domain.high.x):std::clamp(moved.x,center.x-box.w*.5,center.x+box.w*.5);
    if(result.y)result.point.y=std::clamp(moved.y,domain.low.y,domain.high.y);
    return result;
}

Vec2 anchorFromOffset(const Vec2& filteredCenter, const Box& box, double yOffset)
{
    return Vec2{
        filteredCenter.x,
        filteredCenter.y + (0.5 - yOffset) * box.h
    };
}

uint64_t AimRegionCycle::sample(uint64_t initial,const AimPointConfig& cfg,double dtSec){
    const int delay=std::clamp(cfg.regionSwitchDelayMs,0,60000);
    const double speed=std::isfinite(cfg.regionSwitchSpeedPercent)?std::clamp(cfg.regionSwitchSpeedPercent,1.,1000.):100.;
    if(!cfg.regionsEnabled||!delay||cfg.regions.empty()){reset();return initial;}
    if(!ready_||initial_!=initial||delay_!=delay||speed_!=speed||regions_!=cfg.regions){
        reset();ready_=enabled_=true;initial_=index_=initial;delay_=delay;speed_=speed;regions_=cfg.regions;
        return index_;
    }
    if(!travel_&&!paused_&&std::isfinite(dtSec)&&dtSec>0){
        wait_+=std::min(dtSec,.25);
        if(wait_+1e-9>=delay_*.001){++index_;travel_=startTravel_=true;wait_=0;}
    }
    return index_;
}
AimPointMotionResult AimRegionCycle::update(Vec2 point,const Box& box,double dtSec){
    if(!enabled_||!box.valid())return {point};
    const Vec2 normalized{(point.x-box.x)/box.w,(point.y-box.y)/box.h};
    if(startTravel_){
        from_=current_;to_=normalized;elapsed_=0;
        const auto delta=to_-from_;
        duration_=std::max(.01,1.875*std::max(std::abs(delta.x),std::abs(delta.y))/(speed_*.01));
        startTravel_=false;
    }
    bool movingX=false,movingY=false;
    if(travel_){
        movingX=std::abs(to_.x-from_.x)>1e-9;movingY=std::abs(to_.y-from_.y)>1e-9;
        if(!paused_&&std::isfinite(dtSec)&&dtSec>0)elapsed_+=std::min(dtSec,.25);
        const double t=std::clamp(elapsed_/duration_,0.,1.);const double ease=t*t*t*(10+t*(-15+6*t));
        current_=from_+(to_-from_)*ease;
        if(t>=1){travel_=false;wait_=0;current_=to_;}
    }else current_=normalized;
    paused_=false;
    return {{box.x+std::clamp(current_.x,0.,1.)*box.w,box.y+std::clamp(current_.y,0.,1.)*box.h},movingX,movingY};
}

Vec2 computeAnchor(const Vec2& filteredCenter, const Box& box,
                   const AimPointConfig& cfg, uint64_t sampleIndex, const Vec2* cross)
{
    const uint64_t regionSeed=(cfg.randomSeed?cfg.randomSeed:0x9E3779B97F4A7C15ULL)+sampleIndex*0xBF58476D1CE4E5B9ULL;
    if(cfg.regionsEnabled&&!cfg.regions.empty()&&box.valid()){
        double total=0;for(const auto& r:cfg.regions)total+=cleanAimRegion(r).weight;
        if(total>0){
            double pick=unitRandom(regionSeed^0xA25B07A9ULL)*total;AimRegion chosen=cleanAimRegion(cfg.regions.back());
            for(auto r:cfg.regions){r=cleanAimRegion(r);if(r.weight<=0)continue;if(pick<r.weight){chosen=r;break;}pick-=r.weight;}
            const double radius=chosen.radius*std::min(box.w,box.h);
            const Vec2 center{filteredCenter.x+(chosen.x-.5)*box.w,filteredCenter.y+(.5-chosen.y)*box.h};
            const double angle=unitRandom(regionSeed^0x98C75ULL)*6.283185307179586;
            const double distance=std::sqrt(unitRandom(regionSeed^0x387E96ULL))*radius;
            Vec2 point{center.x+distance*std::cos(angle),center.y+distance*std::sin(angle)};
            if(cfg.nearestY&&cross){
                point.y=std::clamp(cross->y,std::max(center.y-radius,filteredCenter.y-box.h*.5),std::min(center.y+radius,filteredCenter.y+box.h*.5));
                const double dx=std::sqrt(std::max(0.,radius*radius-(point.y-center.y)*(point.y-center.y)));
                point.x=center.x+(unitRandom(regionSeed^0x51D3ULL)*2-1)*dx;
            }
            point.x=std::clamp(point.x,filteredCenter.x-box.w*.5,filteredCenter.x+box.w*.5);
            point.y=std::clamp(point.y,filteredCenter.y-box.h*.5,filteredCenter.y+box.h*.5);return point;
        }
    }
    double lo = cfg.pixelY ? cleanAimPixelOffset(cfg.pixelYMin) : cfg.yOffset;
    double hi = cfg.pixelY ? cleanAimPixelOffset(cfg.pixelYMax) : cfg.yOffsetMax;
    if (hi < lo)
        std::swap(lo, hi);

    double offset = lo;
    if (hi > lo)
    {
        const uint64_t seed = (cfg.randomSeed != 0 ? cfg.randomSeed : 0x9E3779B97F4A7C15ULL)
                            + sampleIndex * 0xBF58476D1CE4E5B9ULL;
        offset = lo + (hi - lo) * unitRandom(seed);
    }

    double xLo = cfg.pixelX ? cleanAimPixelOffset(cfg.pixelXMin) : cfg.xOffset;
    double xHi = cfg.pixelX ? cleanAimPixelOffset(cfg.pixelXMax) : cfg.xOffsetMax;
    if (xHi < xLo)
        std::swap(xLo, xHi);
    double xOffset = xLo;
    if (xHi > xLo)
    {
        const uint64_t seed = (cfg.randomSeed != 0 ? cfg.randomSeed : 0x9E3779B97F4A7C15ULL)
                            + sampleIndex * 0xBF58476D1CE4E5B9ULL;
        xOffset = xLo + (xHi - xLo) * unitRandom(seed ^ 0xD6E8FEB86659FD93ULL);
    }

    Vec2 anchor = anchorFromOffset(filteredCenter, box, offset);
    if(cfg.nearestY&&cross&&box.h>0)anchor.y=std::clamp(cross->y,filteredCenter.y+(.5-hi)*box.h,filteredCenter.y+(.5-lo)*box.h);
    anchor.x += (xOffset - 0.5) * box.w;
    if(cfg.pixelX)anchor.x=filteredCenter.x+xOffset;
    if(cfg.pixelY){anchor.y=filteredCenter.y-offset;if(cfg.nearestY&&cross)anchor.y=std::clamp(cross->y,filteredCenter.y-hi,filteredCenter.y-lo);}
    return anchor;
}

}
