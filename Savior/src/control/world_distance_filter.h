#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <deque>

namespace control {
// Positive distance estimates, independent of detector/UI frame rate. This is
// never applied to detection geometry or the controller's aim point.
class WorldDistanceFilter {
    struct Sample { int64_t us; double logValue; };
public:
    struct Options {
        double tau=.38,absoluteRate=8,relativeRate=.10,deadband=.01;
    };
    double update(double sample,int64_t us,const Options& options){
        if(!std::isfinite(sample)||sample<=0)return value_;
        if(us<=lastUs_&&value_>0)return value_;
        const double measured=std::log(sample);
        if(value_<=0||us-lastUs_>1500000){
            reset();value_=sample;lastUs_=us;samples_.push_back({us,measured});return value_;
        }
        const double dt=std::clamp((us-lastUs_)*1e-6,0.,.10);lastUs_=us;
        samples_.push_back({us,measured});
        while(samples_.size()>32||(samples_.size()>1&&us-samples_.front().us>120000))samples_.pop_front();
        std::array<double,32> sorted;size_t count=0;
        for(const auto& s:samples_)sorted[count++]=s.logValue;
        std::sort(sorted.begin(),sorted.begin()+count);
        const double median=count%2?sorted[count/2]:(sorted[count/2-1]+sorted[count/2])*.5;
        const double error=median-std::log(value_);
        if(std::abs(error)>std::log(1.22)){
            if(!pendingUs_||std::abs(median-pendingLog_)>std::log(1.12)){
                pendingLog_=median;pendingUs_=us;pendingCount_=1;
            }else ++pendingCount_;
            if(us-pendingUs_<140000||pendingCount_<3)return value_;
        }else{pendingUs_=0;pendingCount_=0;}
        if(std::abs(error)<options.deadband)return value_;
        const double desired=error*(1-std::exp(-dt/options.tau));
        const double limit=(options.absoluteRate/std::max(.001,value_)+options.relativeRate)*dt;
        value_*=std::exp(std::clamp(desired,-limit,limit));
        return value_;
    }
    bool pending()const{return pendingUs_>0;}
    void reset(){samples_.clear();value_=0;lastUs_=pendingUs_=0;pendingLog_=0;pendingCount_=0;}
private:
    std::deque<Sample> samples_;
    double value_=0,pendingLog_=0;
    int64_t lastUs_=0,pendingUs_=0;
    int pendingCount_=0;
};
}
