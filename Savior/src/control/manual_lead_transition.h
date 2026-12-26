#pragma once

#include <algorithm>
#include <cmath>

namespace control {

// Manual lead is an aimpoint displacement, not another instantaneous velocity
// feedback path. Keep changes in speed/confidence from stepping the aimpoint.
class ManualLeadTransition {
public:
    double update(double requested,double limit,double halfWidth,double imageDt,bool stopped=false,bool reversed=false) {
        if(!std::isfinite(requested)||!std::isfinite(limit)||!std::isfinite(halfWidth)||
           !(imageDt>0)||!std::isfinite(imageDt)||limit<=0||halfWidth<=0){reset();return 0;}
        if(imageDt>.12)reset();
        const double dt=std::min(imageDt,.05);
        requested=std::clamp(requested,-limit,limit);
        // Fast release is authorized by actual motion evidence, never by
        // a near-zero request manufactured by low observation confidence.
        if(reversed)releasing_=true;
        if(stopped)requested=0;
        const bool release=stopped||(releasing_&&value_*requested<0);
        const double alpha=-std::expm1(-dt/(release?.010:.040));
        // Low-amplitude noise gets a small slew budget. Large established lead
        // can unwind proportionally faster, without a long fixed-speed tail.
        const double step=std::max({40.,halfWidth*6.,std::abs(value_)*40.})*dt;
        value_+=std::clamp((requested-value_)*alpha,-step,step);
        value_=std::clamp(value_,-limit,limit);
        if(value_*requested>=0)releasing_=false;
        return value_;
    }
    void reset(){value_=0;releasing_=false;}
private:
    double value_=0;
    bool releasing_=false;
};

} // namespace control
