#pragma once
#include <algorithm>
#include <cmath>

namespace control {
// A continuous estimate with short evidence confirmation. Small/noisy
// innovations cannot repeatedly rebuild, erase or flip an established lead.
class BallisticForecastAxis {
public:
    double update(double measured,double sigma,double dt){
        if(!std::isfinite(measured)||!std::isfinite(sigma)||!(dt>0))return value_;
        const double delta=measured-value_;
        const double band=std::max(.25,2*sigma);
        const int direction=delta>band?1:delta<-band?-1:0;
        if(direction!=direction_){direction_=direction;evidence_=0;}
        if(direction)evidence_+=dt;else evidence_=0;
        // Startup is allowed immediately from the first usable position fit.
        // Later large changes need a short consistent innovation, not a reset.
        const bool supported=!ready_||evidence_>=.025;
        const double quiet=std::clamp(delta,-band,band);
        const double signal=delta-quiet;
        value_+=quiet*(-std::expm1(-dt/.12));
        if(supported)value_+=signal*(-std::expm1(-dt/.025));
        else value_+=signal*(-std::expm1(-dt/.15));
        ready_=true;
        return value_;
    }
private:
    double value_=0,evidence_=0;int direction_=0;bool ready_=false;
};
}
