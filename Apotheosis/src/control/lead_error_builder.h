#pragma once
#include "recovered_pid.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace control {
// Independent bounded error construction. The original tracker, PIDF,
// follow compensation, macro prediction and Smith inputs are never modified.
class LeadErrorBuilder {
public:
    struct Result { double requested=0, applied=0, limit=0, velocity=0; int samples=0; bool limited=false; };
    void reset() { *this = {}; }
    Result update(double center, double ownMotion, double width, int64_t stamp,
                  double imageDt, double controlDt, bool fresh, Vec2 baseError,
                  Vec2 ff, const RecoveredPid& pid) {
        const auto& cfg=pid.config();
        const double limit=.5*width*cfg.leadHalfBox;
        if(!fresh||cfg.maskX||!(limit>0)||!std::isfinite(limit)||
           !std::isfinite(center)||!std::isfinite(ownMotion)||
           !(imageDt>0)||!std::isfinite(imageDt)||!(controlDt>0)||!std::isfinite(controlDt)) {
            reset(); return {};
        }
        if(ready_&&stamp>0&&stamp==stamp_) {
            result_.limit=limit; result_.applied=std::clamp(result_.applied,-limit,limit); return result_;
        }
        if(!ready_||imageDt>.12||(stamp>0&&stamp<stamp_)) {
            reset(); ready_=true; center_=center; stamp_=stamp; result_.limit=limit; return result_;
        }
        const double travel=center-center_+ownMotion;
        center_=center; stamp_=stamp;
        // Small-motion threshold is a speed in box widths/second, not pixels/frame.
        const double minSpeed=std::max(8.,.25*width);
        const double speed=travel/imageDt;
        const int observed=std::abs(speed)>minSpeed?(speed>0?1:-1):0;
        if(observed==candidate_) {
            consecutive_=std::min(5,consecutive_+1);
            candidateSec_+=imageDt;
            candidateTravel_+=travel;
        } else {
            candidate_=observed; consecutive_=1;
            candidateSec_=imageDt; candidateTravel_=travel;
        }
        samples_[count_%5]={travel,imageDt}; ++count_;
        if(count_>=1000) count_=5; // bounded counter; ring remains full
        double distance=0,time=0;
        const int n=std::min(count_,5);
        for(int i=0;i<n;++i){distance+=samples_[i][0];time+=samples_[i][1];}
        // A coherent displacement must clear the observation noise floor.
        // Alternating box jitter cannot build a confirmed direction.
        const double mean=distance/time;
        double variance=0;
        for(int i=0;i<n;++i) {
            const double delta=samples_[i][0]/samples_[i][1]-mean;
            variance+=delta*delta;
        }
        const double uncertainty=n>1?std::sqrt(variance/(n*(n-1))):std::abs(mean);
        const bool confirmed=observed&&consecutive_>=2&&observed*mean>0&&
            std::abs(mean)>std::max(minSpeed,2.0*uncertainty)&&std::abs(distance)>.75;
        double recentDistance=0,recentTime=0;
        for(int i=0;i<std::min(n,2);++i) {
            const auto& sample=samples_[(count_-1-i+5)%5];
            recentDistance+=sample[0];recentTime+=sample[1];
        }
        const double velocity=confirmed?recentDistance/recentTime:0;
        uncertainSec_=confirmed?0:std::min(1.,uncertainSec_+imageDt);
        // A single quiet/opposite sample is not a maneuver. Quiet needs both
        // repeated observations and elapsed time; a coherent opposite movement
        // can release quickly once two samples clear the pixel noise floor.
        const bool stopped=!observed&&consecutive_>=2&&candidateSec_>=.008;
        const bool reversed=observed*result_.applied<0&&consecutive_>=2&&
                            std::abs(candidateTravel_)>.75;
        // Give an isolated outlier time to leave the five-image window even at
        // lower FPS. A genuine stop/turn uses the faster evidence gates above.
        const bool expired=uncertainSec_>=std::max(.040,time+imageDt);
        double wanted=result_.requested;
        if(stopped||reversed||expired) wanted=0;
        bool limited=false;
        bool reducing=false;
        if (confirmed && cfg.algorithm == int(PidAlgorithm::ClassicTest)) {
            // A landing reference must not disappear when FF temporarily fills
            // the output deficit. Keep it tied to confirmed target motion,
            // independent of P/FF authority; the classic PIDF formula is intact.
            const double referenceSpeed = std::max(1.0, .5 * width / .040);
            wanted = limit * velocity / std::hypot(velocity, referenceSpeed);
            if (stopped || reversed || expired) wanted = 0;
        } else if(confirmed) {
            const int dir=observed;
            // Find the smallest extra error which supplies the missing steady
            // tracking counts. Seed D on a COPY only: derivative kicks are not
            // persistent tracking authority. The real PID retains its history.
            const double required=std::abs(velocity)*controlDt/cfg.motionPixelsPerCountX;
            auto steadyStep=[&](double extra) {
                auto copy=pid;
                copy.seedDerivativeAfterPause();
                return copy.update({baseError.x+dir*extra,baseError.y},ff,controlDt);
            };
            auto output=[&](double extra) { return dir*steadyStep(extra).beforeRounding.x; };
            wanted=0;
            if(cfg.kpX>0&&output(0)<required) {
                double lo=0,hi=limit;
                const double ceiling=output(limit);
                if(ceiling<=output(0)+1e-9) hi=0; // already clipped / no authority
                else if(ceiling<required) limited=true;
                else for(int i=0;i<16;++i) {
                    const double mid=(lo+hi)*.5;
                    if(output(mid)<required)lo=mid;else hi=mid;
                }
                wanted=dir*hi;
            }
            // Preserve established lead through a brief P/FF/timing surplus.
            // Sustained lower demand still wins after 20ms. Real deceleration,
            // a maneuver, saturation or a large surplus bypass this grace period
            // so holding cannot keep driving an already excessive correction.
            const bool slowing=std::abs(speed)<.65*std::abs(mean)&&
                               std::abs(velocity)<.65*std::abs(mean);
            const auto heldStep=steadyStep(std::abs(result_.requested));
            const double heldOutput=dir*heldStep.beforeRounding.x;
            auto actualPid=pid;
            const auto actualHeld=actualPid.update({baseError.x+result_.requested,baseError.y},ff,controlDt);
            const bool excessive=heldOutput>2*required+1||
                                 heldStep.saturation.x*dir>0||actualHeld.saturation.x*dir>0;
            reducing=result_.requested*dir>0&&
                     std::abs(wanted)+1e-6<std::abs(result_.requested)&&
                     !stopped&&!reversed&&!slowing&&!excessive;
            if(reducing) {
                demandDropSec_+=imageDt;
                if(demandDropSec_<.020) wanted=result_.requested;
            }
        }
        if(!reducing) demandDropSec_=0;
        wanted=std::clamp(wanted,-limit,limit);
        // Finite two-image transition rather than a long exponential tail.
        // First go to zero on a reversal; never jump directly across both caps.
        if(result_.applied*wanted<0) wanted=0;
        if(std::abs(wanted-result_.requested)>1e-6) remaining_=2;
        double value=result_.applied;
        if(remaining_>0) { value+=(wanted-value)/remaining_; --remaining_; }
        else value=wanted;
        // The steady-demand estimate must not hide a real D kick. Limit only
        // growth which would saturate the actual unmodified PID; release remains
        // fast. Copies include the true derivative history for this check.
        if(std::abs(value)>std::abs(result_.applied)) {
            const double direction=value>0?1.:-1.;
            auto clips=[&](double extra){auto copy=pid;
                return copy.update({baseError.x+extra,baseError.y},ff,controlDt).saturation.x*direction>0;};
            if(clips(value)) {
                limited=true;
                double lo=0,hi=1;
                if(clips(result_.applied))hi=0;
                else for(int i=0;i<12;++i){const double mid=(lo+hi)*.5;
                    if(clips(result_.applied+(value-result_.applied)*mid))hi=mid;else lo=mid;}
                value=result_.applied+(value-result_.applied)*lo;
            }
        }
        result_={wanted,std::clamp(value,-limit,limit),limit,velocity,n,limited};
        return result_;
    }
private:
    bool ready_=false;
    double center_=0, candidateSec_=0, candidateTravel_=0;
    double uncertainSec_=0, demandDropSec_=0;
    int64_t stamp_=0;
    int candidate_=0,consecutive_=0,count_=0,remaining_=0;
    std::array<std::array<double,2>,5> samples_{};
    Result result_{};
};
}
