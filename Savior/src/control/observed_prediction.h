#pragma once
#include "recovered_pid.h"
#include "manual_lead_motion.h"
#include "manual_lead_transition.h"
#include <array>
#include <limits>

namespace control {
// Prediction-only state. Never changes the FF observer or PID coefficients.
class ObservedPrediction {
    struct TunedTransition {
        double value=0;bool releasing=false;
        double update(double requested,double limit,double halfWidth,double imageDt,bool stopped,bool reversed,double smoothing,double response){
            if(!std::isfinite(requested)||!std::isfinite(limit)||!std::isfinite(halfWidth)||!(imageDt>0)||!std::isfinite(imageDt)||limit<=0||halfWidth<=0){reset();return 0;}
            if(imageDt>.12)reset();const double dt=std::min(imageDt,.05);requested=std::clamp(requested,-limit,limit);
            if(reversed)releasing=true;if(stopped)requested=0;
            const bool release=stopped||(releasing&&value*requested<0);
            const double tau=release?(.004+.012*(1-response)):(.008+.064*smoothing);
            const double alpha=-std::expm1(-dt/tau);
            const double step=std::max({40.,halfWidth*6.,std::abs(value)*40.})*(.5+response)*dt;
            value+=std::clamp((requested-value)*alpha,-step,step);value=std::clamp(value,-limit,limit);
            if(value*requested>=0)releasing=false;return value;
        }
        void reset(){value=0;releasing=false;}
    };
    struct Sample {double t=0;Vec2 position{},motion{};};
    struct Fit {Vec2 position{},velocity{},sigma{};double noiseX=0,noiseY=0,ownX=0,ownY=0;bool valid=false;};
    struct Axis {
        ManualLeadMotion motion;
        ManualLeadTransition legacy,unit;
        TunedTransition tunedLegacy,tunedUnit;
        double extra=0,evidence=0,scale=0,gain=0,requested=0,limit=0;
        int sign=0;
    };
    std::array<Sample,257> samples_{};
    std::array<Fit,4> previous_{};
    std::array<Vec2,4> score_{},weight_{};
    Axis x_,y_;
    Vec2 accumulated_{};
    int count_=0,lastScope_=-1;
    double time_=0;
    static double component(Vec2 v,int axis){return axis?v.y:v.x;}
    static double unit(double v,double b){const double r=std::max(1.,b/.040);return b*v/std::hypot(v,r);}
    Fit fit(double window,bool curved) const {
        Fit result;int n=count_;
        while(n>3&&time_-samples_[n-1].t>window)--n;
        if(n<3||(curved&&n<7))return result;
        double mt=0;Vec2 mp{},mm{};
        for(int i=0;i<n;++i){mt+=samples_[i].t;mp+=samples_[i].position;mm+=samples_[i].motion;}
        mt/=n;mp=mp/double(n);mm=mm/double(n);
        double m2=0,m3=0;Vec2 num{},own{};
        for(int i=0;i<n;++i){const double t=samples_[i].t-mt;m2+=t*t;m3+=t*t*t;
            num+=(samples_[i].position-mp)*t;own+=(samples_[i].motion-mm)*t;}
        if(m2<1e-12)return result;
        const Vec2 slope=num/m2,ownSlope=own/m2;
        const double now=time_-mt,cross=m3/m2,qmean=m2/n;
        double q2=0;Vec2 qnum{},curve{};
        if(curved){for(int i=0;i<n;++i){const double t=samples_[i].t-mt,q=t*t-qmean-cross*t;
            q2+=q*q;qnum+=(samples_[i].position-mp)*q;}
            if(q2<1e-16)return result;curve=qnum/q2;
        }
        Vec2 residual{};
        for(int i=0;i<n;++i){const double t=samples_[i].t-mt,q=t*t-qmean-cross*t;
            const Vec2 e=samples_[i].position-mp-slope*t-curve*q;
            residual.x+=e.x*e.x;residual.y+=e.y*e.y;}
        const double dof=std::max(1,n-(curved?3:2)),factor=2*now-cross;
        result.noiseX=std::max(.15,std::sqrt(residual.x/dof));
        result.noiseY=std::max(.15,std::sqrt(residual.y/dof));
        const double variance=1/m2+(curved?factor*factor/q2:0);
        result.sigma={result.noiseX*std::sqrt(variance),result.noiseY*std::sqrt(variance)};
        result.position=mp+slope*now+curve*(now*now-qmean-cross*now);
        result.velocity=slope+curve*factor;
        result.ownX=ownSlope.x;result.ownY=ownSlope.y;result.valid=true;return result;
    }
    double advance(Axis& a,int axis,double raw,double sigma,double velocity,double trendSigma,
                   double extent,double strength,bool moving,double dt,double modelDt,const PredictionParameters& p){
        const auto motion=a.motion.update(raw,sigma,dt);
        const double b=.5*extent;
        const double v=moving?motion.velocity:0,ref=std::max(1.,b/.040);
        a.requested=b*strength*v/std::hypot(v,ref);a.limit=strength*b;
        const double smooth=predictionNumber(p.smoothing,50,0,100)/100;
        const double response=predictionNumber(p.response,50,0,100)/100;
        const double legacy=p.revision>=2?a.tunedLegacy.update(a.requested,a.limit,b,dt,motion.stopped,motion.reversed,smooth,response):a.legacy.update(a.requested,a.limit,b,dt,motion.stopped,motion.reversed);
        const double fast=p.revision>=2?a.tunedUnit.update(unit(moving?motion.velocity:0,b),b,b,dt,motion.stopped,motion.reversed,smooth,response):a.unit.update(unit(moving?motion.velocity:0,b),b,b,dt,motion.stopped,motion.reversed);
        if(!(a.scale>0))a.scale=b;
        a.scale+=(b-a.scale)*(-std::expm1(-modelDt/.100));
        const double desired=unit(velocity,a.scale);
        const double r=std::max(1.,a.scale/.040);
        const double sensitivity=a.scale*r*r/std::pow(velocity*velocity+r*r,1.5);
        const double band=std::max(.20,2*sensitivity*trendSigma);
        const double delta=desired-a.extra;
        const int sign=delta>0?1:delta<0?-1:0;
        if(std::abs(delta)>band){if(sign==a.sign)a.evidence+=modelDt;else if(modelDt>0){a.sign=sign;a.evidence=modelDt;}}
        else a.evidence=std::max(0.,a.evidence-modelDt);
        const double tau=a.evidence>=(.045-.030*response)?(.015+.020*smooth):(.045+.100*smooth);
        a.extra+=(desired-a.extra)*(-std::expm1(-modelDt/tau));
        if(strength<=1)return legacy;
        a.requested=unit(moving?motion.velocity:0,b)+(strength-1)*desired;
        a.limit=b+(strength-1)*a.scale;
        const double split=std::clamp(fast+(strength-1)*a.extra,-b-(strength-1)*a.scale,b+(strength-1)*a.scale);
        return split+(legacy-split)*(axis?feedbackBlend_.y:feedbackBlend_.x);
    }
public:
    struct Result {Vec2 applied{},requested{},limit{},strength{},trend{};double distanceFactor=1;int samples=0;};
    Result update(const Box& box,Vec2 observedPosition,Vec2 own,Vec2 raw,Vec2 uncertainty,double dt,
                  const RecoveredPidConfig& pid,int scope,bool ads,bool fire,bool moving,int frameHeight,int64_t observationUs=0,int targetClass=-1){
        Result out;
        const auto finite=[](Vec2 v){return std::isfinite(v.x)&&std::isfinite(v.y);};
        if(!(dt>0)||!std::isfinite(dt)||!box.valid()||!finite(observedPosition)||!finite(own)||!finite(raw)){reset();return out;}
        if(dt>.12)reset();
        const bool fresh=observationUs<=0||observationUs>lastUs_;
        double modelDt=fresh?(lastUs_>0&&observationUs>0?(observationUs-lastUs_)*1e-6:dt):0;
        if(modelDt>.12){reset();modelDt=dt;}
        scope=std::clamp(scope,0,5);
        Vec2 trend=lastTrend_,sigma=lastSigma_;
        if(fresh){
        time_+=modelDt;
        if(count_)accumulated_+=own+gapMotion_;
        gapMotion_={};gapSeconds_=0;
        for(int i=256;i>0;--i)samples_[i]=samples_[i-1];
        samples_[0]={time_,observedPosition+accumulated_,accumulated_};count_=std::min(257,count_+1);
        while(count_>3&&time_-samples_[count_-1].t>.23)--count_;
        std::array<Fit,4> fits{fit(.060,false),fit(.120,false),fit(.200,false),Fit{}};
        const double alpha=-std::expm1(-modelDt/.040);
        for(int axis=0;axis<2;++axis){
            double sum=0,v=0,s=0;
            const double ownChange=std::abs((axis?fits[0].ownY:fits[0].ownX)-(axis?fits[2].ownY:fits[2].ownX));
            double& feedback=axis?feedbackBlend_.y:feedbackBlend_.x;
            double& hold=axis?feedbackHold_.y:feedbackHold_.x;
            const double disagreement=std::abs(component(fits[0].velocity-fits[2].velocity,axis));
            const double modelNoise=std::hypot(component(fits[0].sigma,axis),component(fits[2].sigma,axis));
            const bool ambiguous=ownChange>30&&disagreement>std::max(80.,6.*modelNoise);
            hold=ambiguous?.250:std::max(0.,hold-modelDt);
            const double uncertain=hold>0?1.:0.;
            feedback+=(uncertain-feedback)*(-std::expm1(-modelDt/(uncertain>feedback?.002:.120)));
            for(int i=0;i<4;++i){if(!fits[i].valid)continue;
                double& score=axis?score_[i].y:score_[i].x;
                if(previous_[i].valid){const double error=component(samples_[0].position-previous_[i].position-previous_[i].velocity*modelDt,axis);
                    score+=alpha*(error*error-score);}
                const double noise=axis?fits[i].noiseY:fits[i].noiseX;
                const double u=component(fits[i].sigma,axis);
                const double penalty=(i==0||i==3)?.020*ownChange:0;
                const double cost=std::sqrt(std::max(0.,score)+noise*noise)+.035*u+penalty;
                const double wanted=1/std::max(.04,cost*cost);
                double& w=axis?weight_[i].y:weight_[i].x;
                w+=alpha*(wanted-w);sum+=w;v+=w*component(fits[i].velocity,axis);s+=w*u;
            }
            (axis?trend.y:trend.x)=sum>1e-12?v/sum:component(raw,axis);
            (axis?sigma.y:sigma.x)=sum>1e-12?s/sum:std::numeric_limits<double>::infinity();
        }
        previous_=fits;
        lastTrend_=trend;lastSigma_=sigma;lastUs_=observationUs;
        }
        auto& p=pid.prediction;
        double x=pid.maskX?0:p.x[scope]==-1?pid.leadHalfBox:p.x[scope],y=pid.maskY?0:p.y[scope];
        x=predictionNumber(x,0,0,kMaxPredictionStrength);y=predictionNumber(y,0,0,kMaxPredictionStrength);
        if(!predictionTriggered(p,scope,ads,fire))x=y=0;
        const double near=p.nearSize[scope],far=p.farSize[scope];
        const bool matchingClass=(p.nearClass[scope]<0||p.nearClass[scope]==targetClass)&&
                                 (p.farClass[scope]<0||p.farClass[scope]==targetClass);
        double nearWeight=0;
        if(far>0&&near>far&&frameHeight>0&&matchingClass){
            const double h=100*std::max(1.,y_.scale>0?y_.scale*2:box.h)/frameHeight;
            const double z=std::clamp((std::log(h)-std::log(far))/(std::log(near)-std::log(far)),0.,1.);
            nearWeight=z*z*(3-2*z);
            const double reduction=p.revision>=2?p.scopeReduction[scope]:p.nearReduction;
            out.distanceFactor=1-predictionNumber(reduction,0,0,100)*.01*nearWeight;
            x*=out.distanceFactor;y*=out.distanceFactor;
        }
        auto effective=p;
        if(p.revision>=2){
            effective.smoothing=p.scopeSmoothing[scope];
            effective.response=p.scopeResponse[scope];
            const double activation=p.enabled[scope]>=.5?(p.nearEnabled[scope]>=.5?1:1-nearWeight):0;
            x*=activation;y*=activation;
        }
        // A selection changes gains, not target identity or the FF/PID state.
        if(lastScope_>=0&&lastScope_!=scope){x_.gain=lastStrength_.x;y_.gain=lastStrength_.y;}
        const bool changed=lastScope_>=0&&lastScope_!=scope;
        lastScope_=scope;
        if(changed)blending_=.080;
        const double blend=blending_>0?-std::expm1(-dt/.020):1;
        x_.gain+=(x-x_.gain)*blend;y_.gain+=(y-y_.gain)*blend;
        blending_=std::max(0.,blending_-dt);
        if(x==0)x_.gain=0;if(y==0)y_.gain=0;
        lastStrength_={x_.gain,y_.gain};out.strength=lastStrength_;
        out.applied.x=advance(x_,0,raw.x,uncertainty.x,trend.x,sigma.x,box.w,x_.gain,moving,dt,modelDt,effective);
        out.applied.y=advance(y_,1,raw.y,uncertainty.y,trend.y,sigma.y,box.h,y_.gain,moving,dt,modelDt,effective);
        out.requested={x_.requested,y_.requested};out.limit={x_.limit,y_.limit};
        out.trend=trend;out.samples=count_;return out;
    }
    void reset(){*this=ObservedPrediction{};}
    bool hasExtra()const{return lastStrength_.x>1||lastStrength_.y>0;}
    bool canResume(int64_t stamp)const{return count_>0&&(lastUs_>0&&stamp>0?stamp>=lastUs_&&stamp-lastUs_<=120000:gapSeconds_<=.12);}
    void pause(Vec2 motion,double dt,int64_t stamp){
        if(!(dt>0)||!std::isfinite(dt)||!canResume(stamp)){reset();return;}
        gapMotion_+=motion;gapSeconds_+=dt;
        if(gapSeconds_>.12){reset();return;}
        for(auto* a:{&x_,&y_}){a->motion.reset();a->legacy.reset();a->unit.reset();a->tunedLegacy.reset();a->tunedUnit.reset();}
    }
private:
    Vec2 lastStrength_{},feedbackBlend_{},feedbackHold_{};double blending_=0;
    Vec2 lastTrend_{},lastSigma_{},gapMotion_{};int64_t lastUs_=0;double gapSeconds_=0;
};
}
