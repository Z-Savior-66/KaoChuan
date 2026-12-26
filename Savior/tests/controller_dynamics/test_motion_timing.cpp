#include "control/recovered_aim_controller.h"
#include "runtime/motion_feedback_window.h"
#include <algorithm>
#include <cmath>
#include <deque>
#include <cstdlib>
#include <iostream>
#include <vector>
using namespace control;
struct Command {double sent,applied;int n;};
struct Image {double t,x;};
double percentile(std::vector<double> v,double p){if(v.empty())return 0;std::sort(v.begin(),v.end());return v[std::min(v.size()-1,size_t(v.size()*p))];}
struct Metrics {double mean,p95,steady,rate,nearMean,nearStd;};
Metrics run(bool user,double speed,int renderHz,bool exact,double lead,double noise,int axis,double actDelay,int fps=240) {
    const double dt=1./fps;constexpr double age=.030;
    const double gain=axis?.4487:.5202;
    ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;
    cfg.buckets.byClassId={Bucket::Aim};
    RecoveredPidConfig p;p.kpX=p.kpY=3;p.kiX=p.kiY=user?10:0;p.kdX=p.kdY=0;
    p.feedforwardX=p.feedforwardY=user?.03f:.009157509f;p.followX=p.followY=user?50:0;
    p.motionDelayMs=24;p.motionPixelsPerCountX=.5202f;p.motionPixelsPerCountY=.4487f;
    p.segmentEnabled=true;p.segment=4;p.smoothMaxPixel=416;p.deadzoneX=p.deadzoneY=2;
    p.maskX=axis==1;p.maskY=axis==0;p.leadHalfBox=float(lead);
    RecoveredAimController ctl;ctl.setConfig(cfg,p);runtime::MotionFeedbackWindow feedback;
    std::deque<Image> images;std::vector<Command> commands;
    double target=60,camera=0,lastCapture=-1,lastTurn=-10;int direction=1;
    std::vector<double> errors,settled,near,rate;
    double lastWorld=60;
    auto us=[](double t){return int64_t(1000000+std::llround(t*1e6));};
    for(int k=0;k<fps*8;++k){
        const double t=k*dt;
        if(t>=.7&&t<6){
            target+=direction*speed*dt;
            if(target>=140){target=140;direction=-1;lastTurn=t;}
            if(target<=-140){target=-140;direction=1;lastTurn=t;}
        }
        camera=0;for(const auto& c:commands)if(c.applied<=t+1e-9)camera+=c.n*gain;
        const double jitter=noise*std::sin(k*1.73);
        images.push_back({t,target-camera+jitter});
        Image image{};bool ready=false;
        while(!images.empty()&&images.front().t<=t-age+1e-9){image=images.front();images.pop_front();ready=true;}
        if(!ready)continue;
        ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=dt;
        in.nowUs=us(t);in.observationTimeUs=us(image.t);in.captureSequence=in.frameIndex=k+1;
        if(exact){
            for(const auto& c:commands){
                if(lastCapture>=0&&c.applied>lastCapture+1e-9&&c.applied<=image.t+1e-9){if(axis)in.motionEventSum.y+=c.n;else in.motionEventSum.x+=c.n;}
                if(c.applied>image.t+1e-9){if(axis)in.pendingMotionPx.y+=c.n*gain;else in.pendingMotionPx.x+=c.n*gain;}
            }
        }else{

            in.motionEventSum=feedback.sample(in.observationTimeUs,true,24);
            in.pendingMotionPx=feedback.pendingCorrection(in.observationTimeUs,24,.5202,.4487);
        }
        const double px=axis?0:image.x,py=axis?image.x:0;
        in.candidates={{{280+px,260+py,80,120},0,.99}};
        const auto out=ctl.update(in);
        const int n=axis?out.counts.y:out.counts.x;
        if(n){
            const double applied=renderHz?std::ceil((t+actDelay)*renderHz-1e-9)/renderHz:t+actDelay;
            commands.push_back({t,applied,n});feedback.add({axis?0:n,axis?n:0,us(t),0});
        }
        const double e=target-camera;
        if(t>1&&t<6){errors.push_back(std::abs(e));if(t-lastTurn>.14)settled.push_back(std::abs(e));
            const double actual=(target-lastWorld)/dt;
            if(t-lastTurn>.14&&std::abs(actual)>1)rate.push_back((axis?out.trackedVelocity.y:out.trackedVelocity.x)/actual);
        }
        if(t>6.5)near.push_back(e);
        lastWorld=target;lastCapture=image.t;
    }
    auto mean=[](const auto& v){double sum=0.;for(double x:v)sum+=x;return v.empty()?0:sum/v.size();};
    double variance=0,m=mean(near);for(double x:near)variance+=(x-m)*(x-m);
    return {mean(errors),percentile(errors,.95),percentile(settled,.95),mean(rate),m,std::sqrt(variance/near.size())};
}
int main(){
    int cases=0;
    const auto check=[](bool ok,const char* reason){if(!ok){std::cerr<<"FAIL "<<reason<<'\n';std::exit(1);}};
    // 30ms image transport, 24ms calibrated feedback, actual command effect
    // quantized to render frames. Exact application ACKs are deliberately absent.
    for(double delay:{.020,.024,.028})for(int render:{120,240})for(int axis:{0,1}){
        const auto r=run(false,700,render,false,0,0,axis,delay);
        if(r.steady>=40)std::cerr<<"lead=0 delay="<<delay<<" render="<<render<<" axis="<<axis<<" steady="<<r.steady<<'\n';
        check(r.steady<40,"timing mismatch must not turn into a large tracking limit cycle");
        check(r.nearStd<1.2&&std::abs(r.nearMean)<2,"stop must settle without a delayed near-point oscillation");
        ++cases;
    }
    for(int fps:{120,240,480})for(int axis:{0,1})for(bool user:{false,true})for(double speed:{0.,300.,700.}){
        const auto r=run(user,speed,240,false,0,.5,axis,.024,fps);
        check(r.steady<32,"both axes must retain tracking across FPS and user FF/follow settings");
        check(r.nearStd<1.2&&std::abs(r.nearMean)<2,"stationary detector noise must not sustain close-range jitter");
        ++cases;
    }
    for(double noise:{0.,.5,1.}){
        const auto r=run(false,0,120,false,.5,noise,0,.020);
        check(r.p95<1.5&&r.nearStd<.6,"manual lead must not amplify stationary small movements");
        ++cases;
    }
    std::cout<<"PASS "<<cases<<" delayed closed loops: 30ms transport, timing mismatch, both axes, FPS, user parameters, stop and lead/noise\n";
}
