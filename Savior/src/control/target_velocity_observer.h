#pragma once

#include "types.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace control {

// Fit position plus integrated, frame-aligned camera motion. Clipping each
// instantaneous velocity to the smaller magnitude rectifies timing jitter and
// systematically loses target speed. Position fitting keeps both signs.
class TargetVelocityObserver {
    class Axis {
        struct Sample { double time=0, position=0, motion=0; };
        struct Fit { double velocity=0, own=0, noise=0, span=.001, uncertainty=0; };
        std::array<Sample,33> samples_{};
        int count_=0, confirmations_=0;
        double time_=0, motion_=0, velocity_=0;

        Fit fit(int n) const {
            double time=0, position=0, motion=0;
            for(int i=0;i<n;++i){time+=samples_[i].time;position+=samples_[i].position;motion+=samples_[i].motion;}
            time/=n;position/=n;motion/=n;
            double denominator=0, numerator=0, own=0;
            for(int i=0;i<n;++i){
                const double dt=samples_[i].time-time;
                denominator+=dt*dt;
                numerator+=(samples_[i].position-position)*dt;
                own+=(samples_[i].motion-motion)*dt;
            }
            Fit result;
            result.velocity=numerator/std::max(denominator,1e-12);
            result.own=own/std::max(denominator,1e-12);
            result.span=std::max(.001,samples_[0].time-samples_[n-1].time);
            for(int i=0;i<n;++i){
                const double residual=samples_[i].position-position-result.velocity*(samples_[i].time-time);
                result.noise+=residual*residual;
            }
            result.noise=std::sqrt(result.noise/std::max(1,n-2));
            result.uncertainty=result.noise/std::sqrt(std::max(denominator,1e-12));
            return result;
        }
    public:
        double maneuver=0, reliability=0, velocitySigma=std::numeric_limits<double>::infinity();
        double update(double observed,double selfMotion,double dt) {
            time_+=dt;
            if(count_)motion_+=selfMotion;
            for(int i=32;i>0;--i)samples_[i]=samples_[i-1];
            samples_[0]={time_,observed+motion_,motion_};count_=std::min(33,count_+1);
            int n=std::min(count_,std::clamp(2*int(.060/dt/2)+1,3,33));
            if(n%2==0)--n;
            maneuver=reliability=0;
            if(n<3){velocity_=0;velocitySigma=std::numeric_limits<double>::infinity();return 0;}
            Fit estimate=fit(n);

            // A confirmed clean maneuver can shorten the window, but only while
            // the camera's own fitted speed is steady. A feedback timing burst
            // must not be mistaken for a target reversal. Each axis resets alone.
            const int shortN=std::min(n,std::clamp(2*int(.012/dt/2)+1,3,9));
            const Fit quick=fit(shortN);
            const double ownChange=std::abs(quick.own-estimate.own);
            const double threshold=std::max(100.,4*std::max(.25,quick.noise)/quick.span+.5*ownChange);
            const bool changed=std::abs(quick.velocity-estimate.velocity)>threshold;
            const bool turning=velocity_*quick.velocity<0||std::abs(quick.velocity)<20||
                std::abs(quick.velocity)>std::abs(velocity_)*1.2+100;
            const bool clean=quick.noise<std::min(.5,std::max(.25,.35*estimate.noise));
            const bool fast=n>shortN&&clean&&changed&&turning&&ownChange<20;
            confirmations_=fast?confirmations_+1:0;
            if(confirmations_>=3){count_=n=shortN;estimate=quick;confirmations_=0;maneuver=1;}

            const double uncertainty=std::max(.5,2*estimate.noise);
            reliability=std::clamp((std::abs(estimate.velocity)*estimate.span-uncertainty)/uncertainty,0.,1.);
            const double minimumSpeed=std::max(30.,2*estimate.noise/estimate.span);
            if((velocity_*estimate.velocity<0&&std::abs(estimate.velocity)>minimumSpeed)||
               (std::abs(estimate.velocity)<20&&std::abs(velocity_)>100))maneuver=1;
            velocitySigma=estimate.uncertainty;
            velocity_=estimate.velocity;
            return velocity_;
        }
    };
public:
    Vec2 update(Vec2 observed,Vec2 selfMotion,double dt) {
        if(!(dt>0)||!std::isfinite(dt)||!finite(observed)||!finite(selfMotion)) {reset();return {};}
        if(dt>.12)reset();
        return {x_.update(observed.x,selfMotion.x,dt),y_.update(observed.y,selfMotion.y,dt)};
    }
    Vec2 velocityUncertainty() const {return {x_.velocitySigma,y_.velocitySigma};}
    Vec2 maneuver() const {return {x_.maneuver,y_.maneuver};}
    Vec2 reliability() const {return {x_.reliability,y_.reliability};}
    void reset(){x_=Axis{};y_=Axis{};}
private:
    static bool finite(Vec2 v){return std::isfinite(v.x)&&std::isfinite(v.y);}
    Axis x_,y_;
};

} // namespace control
