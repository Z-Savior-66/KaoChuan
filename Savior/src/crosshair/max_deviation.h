#pragma once
#include <algorithm>
#include <cmath>
namespace crosshair {
inline bool withinMaxDeviation(double x,double y,int width,int height,double percentX,double percentY) {
    if(width<=0||height<=0||!std::isfinite(x)||!std::isfinite(y))return false;
    const auto clean=[](double v){return std::isfinite(v)?std::clamp(v,0.,50.):50.;};
    return std::abs(x-width*.5)<=width*clean(percentX)/100.+1e-6&&
           std::abs(y-height*.5)<=height*clean(percentY)/100.+1e-6;
}
}
