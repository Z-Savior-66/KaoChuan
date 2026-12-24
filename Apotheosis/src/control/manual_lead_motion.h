#pragma once

#include <algorithm>
#include <cmath>

namespace control {

// Confidence weights incoming velocity observations. It never scales the
// requested lead distance to zero. Stop/turn evidence is tested separately.
class ManualLeadMotion {
public:
    struct Result { double velocity=0; bool stopped=false, reversed=false; };
    Result update(double measured,double uncertainty,double imageDt) {
        if(!std::isfinite(measured)||!(imageDt>0)||
           !std::isfinite(imageDt)||imageDt>.12){reset();return {};}
        const double dt=std::min(imageDt,.05);
        const bool resolved=std::isfinite(uncertainty)&&uncertainty>=0;
        // Weight measurement precision, not speed magnitude: weighting by a
        // travel/noise score gives faster noisy samples more influence and
        // biases an otherwise constant velocity upwards.
        const double relativeNoise=resolved?uncertainty/30.:0;
        const double confidence=resolved?1./(1.+relativeNoise*relativeNoise):0;
        // A poorly resolved measurement cannot confirm that a moving target
        // stopped. Quiet is evidence from motion, not from a zero lead request.
        const bool quiet=resolved&&uncertainty<=15&&
            std::abs(measured)<=std::max(2.,.75*uncertainty);
        quietSec_=quiet?std::min(.1,quietSec_+dt):0;
        quietCount_=quiet?std::min(2,quietCount_+1):0;
        const bool stopped=quietCount_>=2&&quietSec_>=.012;
        const bool strong=resolved&&std::abs(measured)>std::max(8.,2*uncertainty);
        const int observedDirection=strong?(measured>0?1:-1):0;
        if(observedDirection&&observedDirection==candidateDirection_)
            directionSec_=std::min(.1,directionSec_+dt);
        else {candidateDirection_=observedDirection;directionSec_=observedDirection?dt:0;directionCount_=0;}
        directionCount_=observedDirection?std::min(2,directionCount_+1):0;
        bool reversed=false;
        if(candidateDirection_&&directionCount_>=2&&directionSec_>=.012){
            reversed=direction_&&direction_!=candidateDirection_;
            direction_=candidateDirection_;
        }
        if(stopped){velocity_=0;direction_=0;}
        else {
            const double tau=reversed?.006:.006+.034*(1-confidence);
            velocity_+=(measured-velocity_)*(-std::expm1(-dt/tau));
        }
        return {velocity_,stopped,reversed};
    }
    void reset(){velocity_=quietSec_=directionSec_=0;direction_=candidateDirection_=quietCount_=directionCount_=0;}
private:
    double velocity_=0,quietSec_=0,directionSec_=0;
    int direction_=0,candidateDirection_=0,quietCount_=0,directionCount_=0;
};

} // namespace control
