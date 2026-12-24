#pragma once
#include <algorithm>
#include <cmath>
#include <sstream>
#include <string>
#include <vector>

namespace control {
struct AimRegion {
    double x=.5, y=.5, radius=.12, weight=1;
    bool operator==(const AimRegion&) const = default;
};
inline std::vector<AimRegion> defaultAimRegions(){
    return {{.5,.9,.12,45},{.5,.73,.14,23},{.4,.64,.12,19},{.6,.64,.10,13},{.5,.35,.10,10}};
}
inline AimRegion cleanAimRegion(AimRegion r){
    if(!std::isfinite(r.x))r.x=.5;if(!std::isfinite(r.y))r.y=.5;
    if(!std::isfinite(r.radius))r.radius=.12;if(!std::isfinite(r.weight))r.weight=0;
    r.x=std::clamp(r.x,0.,1.);r.y=std::clamp(r.y,0.,1.);
    r.radius=std::clamp(r.radius,0.,.5);r.weight=std::clamp(r.weight,0.,10000.);return r;
}
inline std::vector<AimRegion> parseAimRegions(const std::string& text){
    std::vector<AimRegion> result;std::istringstream input(text);std::string entry;
    while(result.size()<16&&std::getline(input,entry,';')){
        std::replace(entry.begin(),entry.end(),':',' ');std::istringstream fields(entry);AimRegion r;
        if(fields>>r.x>>r.y>>r.radius>>r.weight)result.push_back(cleanAimRegion(r));
    }return result;
}
inline std::string joinAimRegions(const std::vector<AimRegion>& regions){
    std::ostringstream out;out.precision(17);size_t count=0;
    for(auto r:regions){if(count>=16)break;if(count++)out<<';';r=cleanAimRegion(r);out<<r.x<<':'<<r.y<<':'<<r.radius<<':'<<r.weight;}return out.str();
}
}
