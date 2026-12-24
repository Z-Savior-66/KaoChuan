#pragma once
#include "recovered_pid.h"
#include "ballistic_velocity_observer.h"
#include "ballistic_tuning.h"
#include "ballistic_forecast_axis.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace control {
// Independent image-space approximation. No weapon table or world-model input.
// A bounded size curve favors fine, small lead. Its coefficients are a visual
// approximation, not measured flight times or a weapon-specific ballistic law.
class BallisticLead {
public:
    enum Limit { TimeLimit=1, OffsetLimit=2, ScaleUncertain=4, MotionUncertain=8,
                 OffsetLimitY=16, MotionUncertainY=32, ResponseLimited=64, TimeLimitY=256 };
    struct Result {
        Vec2 velocity{}, maneuver{};
        double requested=0, applied=0, limit=0, predictionMs=0;
        double requestedY=0, appliedY=0, limitY=0, predictionMsY=0;
        int flags=0;
        bool restarted=false;
        Vec2 responseConfidence{1,1};
    };
    static double forecastSeconds(double strength,double scale){
        return scale>0?std::min(.6,.020*strength/(scale+.025)*(.15/(scale+.15))):0;
    }
    Result update(const Box& box, Vec2 selfMotion, double frameWidth, double frameHeight,
                  const RecoveredPidConfig& p, double dt, int64_t stamp, bool fresh) {
        if(!fresh){pause(selfMotion,dt,stamp);return {};}
        if(!box.valid() || !(dt>0) || !std::isfinite(dt) ||
           !std::isfinite(frameWidth) || !std::isfinite(frameHeight) || frameWidth<=0 || frameHeight<=0 ||
           !std::isfinite(box.x) || !std::isfinite(box.y) || !std::isfinite(box.w) || !std::isfinite(box.h) ||
           !std::isfinite(selfMotion.x) || !std::isfinite(selfMotion.y)) {reset();return {};}
        const bool restarted=dt+gapDt_>.12 || expired(stamp) || (stamp>0 && lastStamp_>0 && stamp<lastStamp_) ||
           (width_>0 && (width_!=frameWidth || height_!=frameHeight));
        if(restarted)reset();
        width_=frameWidth;height_=frameHeight;
        const auto axes=simpleBallisticProfile(p);
        const double strength=clean(axes.ballisticStrength,0,5),strengthY=axes.ballisticStrengthY;
        const double limit=frameWidth*.20,limitY=frameHeight*.20;
        const bool enabledX=strength>0 && !p.maskX;
        const bool enabledY=strengthY>0 && !p.maskY;
        if(stamp>0 && stamp==lastStamp_) {
            result_.limit=enabledX?limit:0;
            result_.limitY=enabledY?limitY:0;
            result_.applied=std::clamp(result_.applied,-result_.limit,result_.limit);
            result_.appliedY=std::clamp(result_.appliedY,-result_.limitY,result_.limitY);
            value_=std::clamp(value_,-result_.limit,result_.limit);
            valueY_=std::clamp(valueY_,-result_.limitY,result_.limitY);
            if(!enabledX){result_.requested=result_.predictionMs=0;result_.flags&=~(TimeLimit|OffsetLimit|MotionUncertain);}
            if(!enabledY){result_.requestedY=result_.predictionMsY=0;result_.flags&=~(TimeLimitY|OffsetLimitY|MotionUncertainY);}
            if(!enabledX&&!enabledY)result_.flags=0;
            return result_;
        }
        const double inputDt=dt;
        dt+=gapDt_;selfMotion+=gapMotion_;gapDt_=0;gapMotion_={};
        lastStamp_=lastObservationStamp_=stamp;
        const double step=std::min(dt,.05);
        result_={};result_.limit=enabledX?limit:0;result_.limitY=enabledY?limitY:0;result_.restarted=restarted;
        const double observedHeight=scale_>0?scale_*frameHeight:std::max(4.,box.h);
        // Exactly the no-prediction tracking observer: parameters of the
        // forecast cannot change FF, Smith handback or the base P response.
        const Vec2 measured=observer_.update(box.center(),selfMotion,trackingRestart_?inputDt:dt,.120,observedHeight);
        trackingRestart_=false;
        const Vec2 uncertainty=observer_.velocityUncertainty();
        // A small distant box can move coherently below the old reliability or
        // "quiet speed" thresholds. Uncertainty changes smoothing, not the
        // existence of a forecast. FF uses this same continuous velocity.
        const auto smooth=[step](double current,double next,double sigma){
            if(!std::isfinite(sigma))return current;
            const double change=next-current;
            const double uncertain=std::clamp(change,-2*sigma,2*sigma);
            return current+(change-uncertain)*(-std::expm1(-step/.025))+
                uncertain*(-std::expm1(-step/.150));
        };
        velocity_={smooth(velocity_.x,measured.x,uncertainty.x),smooth(velocity_.y,measured.y,uncertainty.y)};
        forecastObserver_.update(box.center(),selfMotion,dt,.160,observedHeight,false);
        const Vec2 normalized=forecastObserver_.normalizedVelocity();
        const Vec2 ns=forecastObserver_.normalizedUncertainty();
        const Vec2 fs=forecastObserver_.velocityUncertainty();
        normalizedVelocity_={forecastX_.update(normalized.x,std::max(ns.x,fs.x/observedHeight),step),
                             forecastY_.update(normalized.y,std::max(ns.y,fs.y/observedHeight),step)};
        result_.velocity=velocity_;
        const bool scaleValid=box.h>=4 && box.y>0 && box.y+box.h<frameHeight && box.h<=frameHeight;
        if(scaleValid) {
            const double sample=box.h/frameHeight;
            samples_[sampleIndex_]=sample;sampleIndex_=(sampleIndex_+1)%3;sampleCount_=std::min(3,sampleCount_+1);
            auto ordered=samples_;std::sort(ordered.begin(),ordered.begin()+sampleCount_);
            const double median=ordered[sampleCount_/2];
            if(!(scale_>0))scale_=median;
            const bool jump=median<scale_*.65 || median>scale_*1.55;
            jumpTime_=jump?jumpTime_+step:0;
            if(!jump || jumpTime_>=.10)scale_+=(median-scale_)*(-std::expm1(-step/.06));
            else result_.flags|=ScaleUncertain;
        } else {
            // Keep the last complete scale while this same target is visible;
            // a cropped box is not evidence that its travel time became zero.
            result_.flags|=ScaleUncertain;
        }
        if(enabledX&&forecastObserver_.reliability().x<.25)result_.flags|=MotionUncertain;
        if(enabledY&&forecastObserver_.reliability().y<.25)result_.flags|=MotionUncertainY;
        if(!enabledX&&!enabledY){value_=valueY_=0;return result_;}
        const double prediction=enabledX?forecastSeconds(strength,scale_):0;
        const double predictionY=enabledY?forecastSeconds(strengthY,scale_):0;
        if(prediction>=.6)result_.flags|=TimeLimit;
        if(predictionY>=.6)result_.flags|=TimeLimitY;
        result_.predictionMs=prediction*1000;
        result_.predictionMsY=predictionY*1000;
        result_.requested=enabledX?normalizedVelocity_.x*scale_*frameHeight*prediction:0;
        result_.requestedY=enabledY?normalizedVelocity_.y*scale_*frameHeight*predictionY:0;
        if(std::abs(result_.requested)>result_.limit)result_.flags|=OffsetLimit;
        if(std::abs(result_.requestedY)>result_.limitY)result_.flags|=OffsetLimitY;
        const double desired=std::clamp(result_.requested,-result_.limit,result_.limit);
        const double desiredY=std::clamp(result_.requestedY,-result_.limitY,result_.limitY);
        // No stop/reversal event clears lead or inserts a zero target. Smooth
        // both signs equally: faster growth than decay would rectify ordinary
        // detection noise into an ever larger forward bias.
        value_+=(desired-value_)*(-std::expm1(-step/.020));
        valueY_+=(desiredY-valueY_)*(-std::expm1(-step/.020));
        value_=std::clamp(value_,-result_.limit,result_.limit);
        valueY_=std::clamp(valueY_,-result_.limitY,result_.limitY);
        result_.applied=value_;
        result_.appliedY=valueY_;
        return result_;
    }
    // No output during a detection gap. Preserve only brief same-target history
    // and account for all successful camera motion before the next observation.
    bool pause(Vec2 selfMotion,double dt,int64_t stamp){
        if(!(dt>0) || !std::isfinite(dt) || !std::isfinite(selfMotion.x) || !std::isfinite(selfMotion.y) ||
           expired(stamp) || (stamp>0 && lastStamp_>0 && stamp<lastStamp_)){reset();return false;}
        if(stamp>0 && stamp==lastStamp_)return width_>0;
        gapDt_+=dt;gapMotion_+=selfMotion;lastStamp_=stamp;
        if(gapDt_>.12)reset();
        return width_>0;
    }
    void reset(){*this=BallisticLead{};}
    void resetTracking(){observer_={};velocity_={};trackingRestart_=true;}
private:
    static double clean(double value,double lo,double hi){return std::isfinite(value)?std::clamp(value,lo,hi):lo;}
    bool expired(int64_t stamp) const{return stamp>0 && lastObservationStamp_>0 && stamp-lastObservationStamp_>120000;}
    BallisticVelocityObserver observer_,forecastObserver_;
    BallisticForecastAxis forecastX_,forecastY_;
    Vec2 velocity_{},normalizedVelocity_{},gapMotion_{};
    Result result_;
    std::array<double,3> samples_{};
    int sampleIndex_=0,sampleCount_=0;
    int64_t lastStamp_=0,lastObservationStamp_=0;
    double scale_=0,jumpTime_=0,value_=0,valueY_=0,width_=0,height_=0,gapDt_=0;
    bool trackingRestart_=false;
};
}
