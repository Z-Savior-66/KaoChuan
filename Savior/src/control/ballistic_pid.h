#pragma once
#include "recovered_pid.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace control {
// The ballistic branch has no integral or derivative state. Its response guard
// changes proportional authority, never the error used to judge a deadzone.
class BallisticPid {
public:
    void setConfig(const RecoveredPidConfig& config) {
        RecoveredPid normalizer;
        auto input=config; input.algorithm=int(PidAlgorithm::BallisticObserved);
        normalizer.setConfig(input);
        const auto clean=simpleBallisticProfile(normalizer.config());
        if(configured_&&(clean.kpX!=config_.kpX||clean.segmentEnabled!=config_.segmentEnabled||clean.segment!=config_.segment))skip_=true;
        if(clean.maskX)carryX_=0;
        if(clean.maskY)carryY_=0;
        config_=clean;configured_=true;
    }
    const RecoveredPidConfig& config()const{return config_;}
    RecoveredPidStep update(Vec2 error,Vec2 velocity,double dtSec,bool holdX=false,bool holdY=false,
                            const RecoveredPidDynamics* =nullptr,Vec2 proportionalScale={1,1}) {
        RecoveredPidStep result;
        if(!std::isfinite(error.x)||!std::isfinite(error.y)||!std::isfinite(dtSec))return result;
        const float dt=std::clamp(float(dtSec),.001f,.1f),ex=float(error.x),ey=float(error.y);
        const auto scale=[](double v){return std::isfinite(v)?float(std::clamp(v,0.,1.)):1.f;};
        float px=config_.maskX||holdX?0:config_.kpX*ex*scale(proportionalScale.x);
        float py=config_.maskY||holdY?0:config_.kpY*ey*scale(proportionalScale.y);
        result.pid={px,py};
        const float dx=config_.deadzoneX,dy=config_.deadzoneY;
        const auto band=[](float r){return r<=.2f?0.f:(r-.2f)/.8f;};
        if(!config_.skipDeadzone){
            if(dx>0&&dy>0){const float r=std::hypot(std::abs(ex)/dx,std::abs(ey)/dy);if(r<1){px*=band(r);py*=band(r);}}
            else if(dx>0&&std::abs(ex)<dx)px*=band(std::abs(ex)/dx);
            else if(dy>0&&std::abs(ey)<dy)py*=band(std::abs(ey)/dy);
        }
        result.afterDeadzone={px,py};
        const float segment=config_.segmentEnabled?config_.segment:3.f;
        // FF supplies the measured motion, not a second projectile forecast.
        // Preserve settings below one complete velocity handoff; cap overdrive.
        const float maxFF=segment/(240.f*.91f);
        const float fx=config_.maskX||holdX||!std::isfinite(velocity.x)?0:
            std::min(config_.feedforwardX,maxFF)*float(velocity.x)*(240.f*dt*.91f/config_.motionPixelsPerCountX);
        const float fy=config_.maskY||holdY||!std::isfinite(velocity.y)?0:
            std::min(config_.feedforwardY,maxFF)*float(velocity.y)*(240.f*dt*.91f/config_.motionPixelsPerCountY);
        if(config_.maskX||holdX)carryX_=0;
        if(config_.maskY||holdY)carryY_=0;
        result.feedforward={fx,fy};
        const float limit=config_.smoothMaxPixel;
        const float x=std::clamp(px+fx,-limit,limit)/segment,y=std::clamp(py+fy,-limit,limit)/segment;
        if(skip_){skip_=false;result.carry={carryX_,carryY_};return result;}
        const auto saturation=[limit](float v){return v!=0&&std::abs(v)>=limit?(v>0?1.:-1.):0.;};
        result.saturation={saturation(px+fx),saturation(py+fy)};
        result.beforeRounding={x,y};
        result.counts={quantize(x,carryX_),quantize(y,carryY_)};
        result.carry={carryX_,carryY_};return result;
    }
    void reset(){carryX_=carryY_=0;configured_=skip_=false;}
    void resetAxes(bool x,bool y){if(x)carryX_=0;if(y)carryY_=0;}
    void resetIntegral(){}
    void seedDerivativeAfterPause(){}
private:
    static int quantize(float value,float& carry){
        const float total=value+carry;
        if(!std::isfinite(total)||std::abs(total)>float(std::numeric_limits<int>::max()-1)){carry=0;return 0;}
        const int sent=int(std::round(total));carry=total-float(sent);return sent;
    }
    RecoveredPidConfig config_{};
    float carryX_=0,carryY_=0;
    bool configured_=false,skip_=false;
};
}
