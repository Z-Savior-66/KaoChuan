#pragma once
#include "follow_compensator.h"
#include <array>

namespace control {
// Bias learning is useful after the proportional catch-up has settled. Do not
// memorize the transient caused by constructing a new projectile aim point.
class BallisticFollowCompensator {
public:
    Vec2 update(Vec2 error,Vec2 frameSize,Vec2 strength,int64_t stamp,double dt,Vec2 maneuver={}) {
        if(stamp<=0||stamp!=stamp_){
            elapsed_+=std::clamp(dt,0.,.05);
            if(!ready_){filtered_=error;ready_=true;}
            else filtered_+=(error-filtered_)*(-std::expm1(-std::min(dt,.05)/.04));
            Vec2 older=filtered_;
            for(int i=0;i<count_;++i)if(elapsed_-history_[i].time>=.15){older=history_[i].error;break;}
            const auto transient=[&](double e,double old){return elapsed_<.20||std::abs(e-old)>std::max(2.,.20*std::abs(e));};
            unstable_={transient(filtered_.x,older.x)?1.:0.,transient(filtered_.y,older.y)?1.:0.};
            for(int i=127;i>0;--i)history_[i]=history_[i-1];
            history_[0]={elapsed_,filtered_};count_=std::min(128,count_+1);stamp_=stamp;
        }
        const auto hold=[](double saturated,double transient,double e){return saturated!=0?saturated:transient?std::copysign(1.,e):0.;};
        inner_.setSaturation({hold(saturated_.x,unstable_.x,error.x),hold(saturated_.y,unstable_.y,error.y)});
        return inner_.update(error,frameSize,strength,stamp,dt,maneuver);
    }
    void setSaturation(Vec2 direction){saturated_=direction;}
    void reset(){*this=BallisticFollowCompensator{};}
    Vec2 errorRate()const{return inner_.errorRate();}
    int stateX()const{return inner_.stateX();}
    int stateY()const{return inner_.stateY();}
private:
    struct Sample{double time=0;Vec2 error{};};
    FollowCompensator inner_;
    std::array<Sample,128> history_{};
    Vec2 filtered_{},unstable_{},saturated_{};
    double elapsed_=0;int count_=0;int64_t stamp_=0;bool ready_=false;
};
}
