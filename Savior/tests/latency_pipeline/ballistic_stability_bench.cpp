// Deterministic projectile-intercept/control bench. No device or game I/O.
#include "control/recovered_aim_controller.h"
#include "runtime/motion_feedback_window.h"
#include "ballistic-stability/reference/recovered_aim_controller.h"
#include <algorithm>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <queue>
#include <string>
#include <vector>

struct Current {
    using Controller=control::RecoveredAimController;using Config=control::ControllerConfig;
    using Pid=control::RecoveredPidConfig;using Input=control::ControlInput;
    static constexpr auto aim=control::Bucket::Aim;
};
struct Previous {
    using Controller=ballistic_stability_reference::RecoveredAimController;using Config=ballistic_stability_reference::ControllerConfig;
    using Pid=ballistic_stability_reference::RecoveredPidConfig;using Input=ballistic_stability_reference::ControlInput;
    static constexpr auto aim=ballistic_stability_reference::Bucket::Aim;
};
struct Scenario {
    std::string name;int fps=240,render=240,motion=0,disturbance=0;
    double speed=80,flight=1,age=.025,actualDelay=.010,calibration=.010,gainRatio=1;
    double kp=2,ff=.05,follow=5,segment=10,duration=8,deadzone=0,noiseHz=7,heightHz=2.4,jitter=0;
    bool oracle=false,vertical=false;
};
constexpr double pi=3.14159265358979323846;
double targetPosition(double t,const Scenario& s){
    t=std::max(0.,t);
    if(s.motion==1)return 0;
    if(s.motion==2)return s.speed/(2*pi*.3)*std::sin(2*pi*.3*t);
    if(s.motion==3){const double phase=std::fmod(t,4.);return s.speed*(phase<=2?phase:4-phase);}
    if(s.motion==4){const double u=std::clamp((t-3.)/.5,0.,1.);return s.speed*t+s.speed*.5*(u*u*u-.5*u*u*u*u)+s.speed*std::max(0.,t-3.5);}
    if(s.motion==5)return s.speed*std::min(t,4.);
    return s.speed*t;
}
double targetVelocity(double t,const Scenario& s){return (targetPosition(t+.0001,s)-targetPosition(t-.0001,s))/.0002;}
struct Command {double apply;int counts;bool operator<(const Command& b)const{return apply>b.apply;}};
struct Sent {double sent,apply;int counts;};
struct Capture {int frame;double time,camera;};
struct Metric {double rms=0,p95=0,leadStd=0,leadBias=0,stepP95=0,tail=0,velocityRms=0,leadRms=0;int loss=0,n=0;};
double mean(const std::vector<double>& v){double a=0;for(double x:v)a+=x;return v.empty()?0:a/v.size();}
double rms(const std::vector<double>& v){double a=0;for(double x:v)a+=x*x;return std::sqrt(a/std::max<size_t>(1,v.size()));}
double percentile(std::vector<double> v,double p){if(v.empty())return 0;std::sort(v.begin(),v.end());return v[std::min(v.size()-1,size_t(v.size()*p))];}

template<class Version>Metric run(const Scenario& s,const std::filesystem::path& trace={}){
    typename Version::Config cfg;cfg.frameWidth=cfg.fovWidth=416;cfg.frameHeight=cfg.fovHeight=320;
    cfg.buckets.byClassId={Version::aim};cfg.world.enabled=false;
    typename Version::Pid p;p.algorithm=3;p.kpX=float(s.kp);p.kpY=0;p.kiX=p.kiY=p.kdX=p.kdY=0;
    p.feedforwardX=float(s.ff);p.followX=float(s.follow);p.followY=0;p.deadzoneX=p.deadzoneY=float(s.deadzone);
    p.ballisticStrength=2.5;p.ballisticMaxTimeMs=1500;p.ballisticMaxOffsetPercent=100;
    p.motionDelayMs=float(s.calibration*1000);p.motionPixelsPerCountX=.5268f;p.motionPixelsPerCountY=.5937f;
    p.segmentEnabled=true;p.segment=float(s.segment);p.smoothMaxPixel=416;p.maskY=true;
    if(s.vertical){p.kpY=p.kpX;p.kpX=0;p.feedforwardY=p.feedforwardX;p.feedforwardX=0;p.followY=p.followX;p.followX=0;p.maskY=false;p.maskX=true;}
    typename Version::Controller ctl;ctl.setConfig(cfg,p);runtime::MotionFeedbackWindow feedback;
    std::priority_queue<Command> commands;std::vector<Sent> sent;std::deque<Capture> images;
    const double dt=1./s.fps,actualGain=(s.vertical?p.motionPixelsPerCountY:p.motionPixelsPerCountX)*s.gainRatio;
    double nextCapture=0,camera=0,lastImage=-1,lastUpdate=-1,lastLead=0;
    int frame=0;std::vector<double> errors,leads,steps,velocityErrors,leadErrors,tail;
    std::ofstream log;if(!trace.empty()){log.open(trace);log<<std::setprecision(10)<<"time,capture,world,camera,box_x,box_h,true_velocity,velocity,ideal_lead,lead,forecast_ms,follow_offset,pending,counts,intercept_error,has_target\n";}
    Metric m;
    while(nextCapture<s.duration||!images.empty()){
        const bool capture=nextCapture<s.duration&&(images.empty()||nextCapture<=images.front().time+s.age);
        const double now=capture?nextCapture:images.front().time+s.age;
        while(!commands.empty()&&commands.top().apply<=now+1e-10){camera+=commands.top().counts*actualGain;commands.pop();}
        if(capture){images.push_back({frame++,nextCapture,camera});nextCapture+=dt*(1+s.jitter*std::sin(frame*1.731));continue;}
        const auto im=images.front();images.pop_front();
        const double world=targetPosition(im.time,s),baseHeight=.020*p.ballisticStrength*320/s.flight;
        double noise=0,height=baseHeight;
        if(s.disturbance==1)noise=1.5*std::sin(2*pi*s.noiseHz*im.time)+.4*std::sin(im.frame*2.173);
        if(s.disturbance==2)height*=1+.22*std::sin(2*pi*s.heightHz*im.time);
        if(s.disturbance==3){noise=1.5*std::sin(2*pi*s.noiseHz*im.time);height*=1+.18*std::sin(2*pi*s.heightHz*im.time);}
        if(s.disturbance==4&&im.frame%79<2)noise=12;
        if(s.disturbance==5)noise=std::round(world-im.camera)-(world-im.camera);
        const double center=s.vertical?160:208,extent=s.vertical?320:416;
        const double cx=center+world-im.camera+noise;
        typename Version::Input in;in.cross={208,160};in.dtSec=lastUpdate<0?dt:now-lastUpdate;in.trackingDtSec=lastImage<0?dt:im.time-lastImage;
        in.observationTimeUs=int64_t(1000000+std::llround(im.time*1e6));in.nowUs=int64_t(1000000+std::llround(now*1e6));
        in.captureSequence=in.frameIndex=im.frame+1;in.detectionFresh=in.detectionFrameFresh=true;
        if(cx>-baseHeight*.2&&cx<extent+baseHeight*.2){
            if(s.vertical)in.candidates={{{208-baseHeight*.2,cx-height*.5,baseHeight*.4,height},0,.99}};
            else in.candidates={{{cx-baseHeight*.2,160-height*.5,baseHeight*.4,height},0,.99}};
        }
        if(s.oracle){for(const auto& e:sent){if(lastImage>=0&&e.apply>lastImage+1e-10&&e.apply<=im.time+1e-10)in.motionEventSum.x+=e.counts*s.gainRatio;
                if(e.apply>im.time+1e-10)in.pendingMotionPx.x+=e.counts*actualGain;}}
        else {const auto motion=feedback.sample(in.observationTimeUs,true,s.calibration*1000);const auto pending=feedback.pendingCorrection(in.observationTimeUs,s.calibration*1000,p.motionPixelsPerCountX,p.motionPixelsPerCountY);
            in.motionEventSum={motion.x,motion.y};in.pendingMotionPx={pending.x,pending.y};}
        if(s.vertical&&s.oracle){in.motionEventSum.y=in.motionEventSum.x;in.motionEventSum.x=0;in.pendingMotionPx.y=in.pendingMotionPx.x;in.pendingMotionPx.x=0;}
        const auto out=ctl.update(in);
        double lead=out.leadApplied;
        if(s.vertical){if constexpr(std::is_same_v<Version,Current>)lead=out.ballisticAppliedY;else lead=0;}
        const double velocity=s.vertical?out.trackedVelocity.y:out.trackedVelocity.x;
        const int counts=s.vertical?out.counts.y:out.counts.x;
        // At this firing instant the next projectile travels for flight seconds.
        // We score the actual camera aim against the known future target position.
        const double intercept=targetPosition(now+s.flight,s)-camera;
        const double ideal=targetPosition(im.time+s.flight,s)-world;
        const double v=targetVelocity(im.time,s);
        if(im.time>1.5){errors.push_back(std::abs(intercept));leads.push_back(lead);steps.push_back(std::abs(lead-lastLead));
            velocityErrors.push_back(velocity-v);leadErrors.push_back(lead-ideal);m.loss+=!out.hasTarget;++m.n;}
        if(im.time>s.duration-1)tail.push_back(std::abs(intercept));
        if(log)log<<now<<','<<im.time<<','<<world<<','<<camera<<','<<cx<<','<<height<<','<<v<<','<<velocity<<','<<ideal<<','<<lead<<','<<out.ballisticPredictionMs<<','<<(s.vertical?out.controlAnchor.y-out.anchor.y-lead:out.controlAnchor.x-out.anchor.x-lead)<<','<<(s.vertical?in.pendingMotionPx.y:in.pendingMotionPx.x)<<','<<counts<<','<<intercept<<','<<out.hasTarget<<'\n';
        if(counts){double apply=now+s.actualDelay;if(s.render)apply=std::ceil(apply*s.render-1e-9)/s.render;
            commands.push({apply,counts});sent.push_back({now,apply,counts});feedback.add({s.vertical?0:counts,s.vertical?counts:0,in.nowUs,0});}
        lastImage=im.time;lastUpdate=now;lastLead=lead;
    }
    m.rms=rms(errors);m.p95=percentile(errors,.95);m.leadBias=mean(leadErrors);m.leadRms=rms(leadErrors);m.velocityRms=rms(velocityErrors);
    const double avg=mean(leads);for(auto& x:leads)x-=avg;m.leadStd=rms(leads);m.stepP95=percentile(steps,.95);m.tail=rms(tail);return m;
}

int main(int argc,char** argv){
    const std::filesystem::path output=argc>1?argv[1]:".";std::filesystem::create_directories(output);
    if(argc>2)control::ballistic_detail::tuning.windowHorizon=std::stod(argv[2]);
    if(argc>3)control::ballistic_detail::tuning.uncertaintyTau=std::stod(argv[3]);
    if(argc>4)control::ballistic_detail::tuning.responseBudget=std::stod(argv[4]);
    if(argc>5)control::ballistic_detail::tuning.velocityTrend=std::stod(argv[5]);
    if(argc>6&&std::stoi(argv[6])!=0){std::cerr<<"Camera-alignment experiment was rejected; argument must be 0\n";return 2;}
    if(argc>7)control::ballistic_detail::tuning.adaptiveResponse=std::stoi(argv[7])!=0;
    if(argc>8)control::ballistic_detail::tuning.responseCeiling=std::stod(argv[8]);
    std::ofstream summary(output/"summary.csv");summary<<"case,version,motion,noise,fps,render,flight,age,actual_delay,calibration,gain,kp,ff,follow,segment,rms,p95,lead_std,lead_bias,step_p95,tail,velocity_rms,lead_rms,lost,frames,vertical,deadzone,noise_hz,height_hz,jitter\n";
    int cases=0;
    auto emit=[&](Scenario s,bool save=false){
        s.name="case-"+std::to_string(cases++);
        for(int version=0;version<2;++version){const auto path=save?output/(s.name+(version?"-new.csv":"-old.csv")):std::filesystem::path{};
            const auto m=version?run<Current>(s,path):run<Previous>(s,path);
            summary<<std::setprecision(10)<<s.name<<','<<version<<','<<s.motion<<','<<s.disturbance<<','<<s.fps<<','<<s.render<<','<<s.flight<<','<<s.age<<','<<s.actualDelay<<','<<s.calibration<<','<<s.gainRatio<<','<<s.kp<<','<<s.ff<<','<<s.follow<<','<<s.segment<<','<<m.rms<<','<<m.p95<<','<<m.leadStd<<','<<m.leadBias<<','<<m.stepP95<<','<<m.tail<<','<<m.velocityRms<<','<<m.leadRms<<','<<m.loss<<','<<m.n<<','<<s.vertical<<','<<s.deadzone<<','<<s.noiseHz<<','<<s.heightHz<<','<<s.jitter<<'\n';
        }
    };
    for(double flight:{.08,.25,1.})for(int motion:{0,1,2,3,4,5})for(int noise:{0,1,2,3,4,5}){
        Scenario s;s.flight=flight;s.motion=motion;s.disturbance=noise;emit(s,flight==1&&motion<=1);
    }
    for(double flight:{.25,1.})for(double delay:{.006,.010,.020,.040})for(int render:{120,240})for(double gain:{.9,1.,1.1})for(double follow:{0.,5.}){
        Scenario s;s.flight=flight;s.actualDelay=delay;s.render=render;s.gainRatio=gain;s.follow=follow;s.disturbance=3;emit(s,flight==1&&gain==1&&render==240);
    }
    for(int fps:{60,120,240,480})for(double kp:{.4,1.,2.,4.,8.})for(double ff:{0.,.02,.05,.1})for(double follow:{0.,5.}){
        Scenario s;s.fps=fps;s.kp=kp;s.ff=ff;s.follow=follow;s.disturbance=3;emit(s);
    }
    // Post-selection validation: previously unused rates, frequencies, scales,
    // deadzones, image ages, gains, timing jitter and both output axes.
    int validation=0;
    for(bool vertical:{false,true})for(int fps:{90,165,300})for(double flight:{.12,.45,1.})for(double delay:{.008,.016,.026})for(int variant:{0,1}){
        Scenario s;const int index=validation++;s.vertical=vertical;s.fps=fps;s.render=144;s.flight=flight;s.actualDelay=delay;
        s.age=variant?.037:.018;s.gainRatio=variant?1.06:.94;s.kp=variant?3:1.5;s.speed=variant?100:70;
        s.ff=10/(240*.91)*(variant?1.2:.8);s.follow=index%3==0?0:index%3==1?2:8;s.deadzone=variant?5:2;
        s.noiseHz=variant?9.1:3.7;s.heightHz=3.1;s.jitter=.15;s.disturbance=3;
        emit(s,vertical&&flight==1&&fps==165&&delay==.016);
    }
    std::cout<<"PAIRED "<<cases<<" synthetic cases, calibration 10ms, long flight 1s; no real-game accuracy claim\n";
}
