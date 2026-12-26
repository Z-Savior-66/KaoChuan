#pragma once
#include "types.h"
#include "ballistic_tuning.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace control {
// Independent ballistic observer. A continuous position fit spans pixel-sized
// plateaus of a distant detection; no stop/turn event shortens or clears it.
class BallisticVelocityObserver {
    struct Sample { double time=0;Vec2 position{};double sizeClock=0; };
public:
    Vec2 update(Vec2 position,Vec2 selfMotion,double dt,double window=.120,double height=1,bool allowTrend=true){
        if(count_)motion_+=selfMotion;
        time_+=dt;
        sizeClock_+=(lastHeight_>0?.5*(lastHeight_+height):height)*dt;lastHeight_=height;
        for(int i=256;i>0;--i)samples_[i]=samples_[i-1];
        samples_[0]={time_,position+motion_,sizeClock_};count_=std::min(257,count_+1);
        while(count_>3 && samples_[0].time-samples_[count_-1].time>.54) --count_;
        if(count_<3)return {};
        int n=count_;while(n>3&&samples_[0].time-samples_[n-1].time>window)--n;
        double meanTime=0,meanSize=0;Vec2 mean;
        for(int i=0;i<n;++i){meanTime+=samples_[i].time;meanSize+=samples_[i].sizeClock;mean+=samples_[i].position;}
        meanTime/=n;meanSize/=n;mean=mean/double(n);
        double denominator=0,sizeDenominator=0;Vec2 numerator,sizeNumerator;
        for(int i=0;i<n;++i){
            const double t=samples_[i].time-meanTime;
            denominator+=t*t;numerator+=(samples_[i].position-mean)*t;
            const double s=samples_[i].sizeClock-meanSize;sizeDenominator+=s*s;sizeNumerator+=(samples_[i].position-mean)*s;
        }
        Vec2 velocity=numerator/std::max(denominator,1e-12);
        normalized_=sizeNumerator/std::max(sizeDenominator,1e-12);
        Vec2 residual,sizeResidual;
        for(int i=0;i<n;++i){
            const Vec2 e=samples_[i].position-mean-velocity*(samples_[i].time-meanTime);
            residual.x+=e.x*e.x;residual.y+=e.y*e.y;
            const Vec2 se=samples_[i].position-mean-normalized_*(samples_[i].sizeClock-meanSize);
            sizeResidual.x+=se.x*se.x;sizeResidual.y+=se.y*se.y;
        }
        const Vec2 noise{std::sqrt(residual.x/(n-2)),std::sqrt(residual.y/(n-2))};
        sigma_=noise/std::sqrt(std::max(denominator,1e-12));
        normalizedSigma_={std::sqrt(sizeResidual.x/(n-2)/std::max(sizeDenominator,1e-12)),
                          std::sqrt(sizeResidual.y/(n-2)/std::max(sizeDenominator,1e-12))};
        const double span=std::max(.001,samples_[0].time-samples_[n-1].time);
        const auto confidence=[span](double v,double n){const double band=std::max(.5,2*n);
            return std::clamp((std::abs(v)*span-band)/band,0.,1.);};
        reliability_={confidence(velocity.x,noise.x),confidence(velocity.y,noise.y)};
        if(allowTrend&&n>=8&&span>.10&&ballistic_detail::tuning.velocityTrend>0){
            Vec2 trend;
            velocity=currentSlope(n,mean,meanTime,velocity,false,{1,1},trend,&sigma_);
            Vec2 unused;
            normalized_=currentSlope(n,mean,meanSize,normalized_,true,trend,unused);
        }
        return velocity;
    }
    Vec2 velocityUncertainty() const{return sigma_;}
    Vec2 reliability() const{return reliability_;}
    Vec2 normalizedVelocity() const{return normalized_;}
    Vec2 normalizedUncertainty() const{return normalizedSigma_;}
private:
    Vec2 currentSlope(int n,Vec2 mean,double origin,Vec2 linear,bool sizeAxis,Vec2 permitted,Vec2& confidenceOut,Vec2* uncertainty=nullptr)const{
        std::array<double,257> t{},q{};double m2=0,m3=0;
        for(int i=0;i<n;++i){t[i]=(sizeAxis?samples_[i].sizeClock:samples_[i].time)-origin;m2+=t[i]*t[i];m3+=t[i]*t[i]*t[i];}
        const double cross=m3/std::max(m2,1e-12),squareMean=m2/n;double denom=0;Vec2 numerator;
        for(int i=0;i<n;++i){q[i]=t[i]*t[i]-squareMean-cross*t[i];denom+=q[i]*q[i];numerator+=(samples_[i].position-mean)*q[i];}
        const Vec2 curve=numerator/std::max(denom,1e-18);Vec2 residual;
        for(int i=0;i<n;++i){const Vec2 e=samples_[i].position-mean-linear*t[i]-curve*q[i];residual.x+=e.x*e.x;residual.y+=e.y*e.y;}
        const auto correct=[&](double slope,double curvature,double variance,double permit,double& weight){
            const double sigma=std::max(.15,std::sqrt(variance/(n-3)))/std::sqrt(std::max(denom,1e-18));
            weight=permit*std::clamp((std::abs(curvature)/sigma-3.)/3.,0.,1.);
            return slope+weight*curvature*(2*t[0]-cross)*ballistic_detail::tuning.velocityTrend;
        };
        const Vec2 result{correct(linear.x,curve.x,residual.x,permitted.x,confidenceOut.x),correct(linear.y,curve.y,residual.y,permitted.y,confidenceOut.y)};
        if(uncertainty){
            const Vec2 sigma{std::sqrt(residual.x/(n-3)/std::max(m2,1e-12)),std::sqrt(residual.y/(n-3)/std::max(m2,1e-12))};
            uncertainty->x+=(sigma.x-uncertainty->x)*confidenceOut.x;
            uncertainty->y+=(sigma.y-uncertainty->y)*confidenceOut.y;
        }
        return result;
    }
    std::array<Sample,257> samples_{};
    int count_=0;
    double time_=0,sizeClock_=0,lastHeight_=0;
    Vec2 motion_{},reliability_{},normalized_{};
    Vec2 sigma_{std::numeric_limits<double>::infinity(),std::numeric_limits<double>::infinity()};
    Vec2 normalizedSigma_{std::numeric_limits<double>::infinity(),std::numeric_limits<double>::infinity()};
};
}
