#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
namespace depth {
// FPS is an upper bound. Foreground detection always gets the larger GPU budget.
inline int64_t budgetPeriodUs(int fps,double costMs,bool aimActive){
    const double duty=aimActive?.08:.25;
    const double measured=std::isfinite(costMs)&&costMs>0?costMs:0;
    const double requested=1000000./std::clamp(fps,1,120);
    return int64_t(std::max({requested,measured*1000/duty,aimActive?100000.:0.}));
}
}
