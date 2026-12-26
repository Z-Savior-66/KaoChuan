#pragma once
#include "types.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace control {
// Collects only distinct images of one complete central target/class.
// Time, source freshness and configuration identity are checked by the caller.
class PredictionReferenceSampler {
public:
    struct Result {
        bool valid=false;
        double percent=0;
        int classId=-1,samples=0,total=0;
        enum Error {None,NotEnough,LowCoverage,Unstable,GeometryChanged} error=NotEnough;
    };
    void begin(int version,int64_t captured,std::vector<int> priority){
        *this=PredictionReferenceSampler{};lastVersion_=version;lastCaptured_=captured;priority_=std::move(priority);
    }
    bool observe(int version,int64_t captured,int width,int height,const std::vector<Candidate>& candidates){
        if(version==lastVersion_||captured<=lastCaptured_)return false;
        if(version<lastVersion_)geometryChanged_=true;
        lastVersion_=version;lastCaptured_=captured;++total_;
        if(width<=0||height<=0)return true;
        if(width_>0&&(width_!=width||height_!=height))geometryChanged_=true;
        width_=width;height_=height;
        if(geometryChanged_)return true;
        const auto central=[&](const Candidate& c){
            const auto& b=c.box;
            return c.classId>=0&&std::isfinite(c.confidence)&&c.confidence>=.25&&
                std::isfinite(b.x)&&std::isfinite(b.y)&&std::isfinite(b.w)&&std::isfinite(b.h)&&b.valid()&&
                b.x>0&&b.y>0&&b.x+b.w<width&&b.y+b.h<height&&
                std::hypot(b.centerX()-width*.5,b.centerY()-height*.5)<std::min(width,height)*.2;
        };
        int selectedClass=class_;
        if(selectedClass<0){
            int bestRank=std::numeric_limits<int>::max();double bestDistance=1e30;
            for(const auto& c:candidates)if(central(c)){
                const auto it=std::find(priority_.begin(),priority_.end(),c.classId);
                if(!priority_.empty()&&it==priority_.end())continue;
                const int rank=int(it-priority_.begin());
                const double d=std::hypot(c.box.centerX()-width*.5,c.box.centerY()-height*.5);
                if(rank<bestRank||(rank==bestRank&&d<bestDistance)){bestRank=rank;bestDistance=d;selectedClass=c.classId;}
            }
        }
        int count=0;Box box;
        for(const auto& c:candidates)if(c.classId==selectedClass&&central(c)){++count;box=c.box;}
        if(count!=1)return true;
        if(!values_.empty()&&(std::abs(box.centerX()-lastBox_.centerX())>std::max(10.,lastBox_.w*2)||
                            std::abs(box.centerY()-lastBox_.centerY())>std::max(10.,lastBox_.h*2)))return true;
        class_=selectedClass;lastBox_=box;values_.push_back(100*box.h/height);return true;
    }
    Result result()const{
        Result r;r.samples=int(values_.size());r.total=total_;r.classId=class_;
        if(geometryChanged_){r.error=Result::GeometryChanged;return r;}
        if(values_.size()<8)return r;
        if(values_.size()<total_*.8){r.error=Result::LowCoverage;return r;}
        auto sorted=values_;std::sort(sorted.begin(),sorted.end());r.percent=sorted[sorted.size()/2];
        if(!(r.percent>0)||!std::isfinite(r.percent)||
           (sorted[sorted.size()*3/4]-sorted[sorted.size()/4])/r.percent>.15){r.error=Result::Unstable;return r;}
        r.valid=true;r.error=Result::None;return r;
    }
    int samples()const{return int(values_.size());}
    int total()const{return total_;}
    int64_t lastCaptured()const{return lastCaptured_;}
private:
    std::vector<double> values_;
    std::vector<int> priority_;
    int lastVersion_=-1,width_=0,height_=0,total_=0,class_=-1;
    int64_t lastCaptured_=0;
    bool geometryChanged_=false;
    Box lastBox_{};
};
}
