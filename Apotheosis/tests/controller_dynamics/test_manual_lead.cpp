#include "control/recovered_aim_controller.h"
#include "control/manual_lead_transition.h"
#include "runtime/motion_feedback_window.h"
#include <algorithm>
#include <cmath>
#include <deque>
#include <iostream>
#include <cstdlib>
#include <limits>
#include <vector>
using namespace control;
struct Move{double applied;int n;};
struct Image{double t,x,width;};
double mean(const std::vector<double>& v){double sum=0;for(double x:v)sum+=x;return v.empty()?0:sum/v.size();}
double p95(std::vector<double> v){std::sort(v.begin(),v.end());return v.empty()?0:v[size_t(.95*(v.size()-1))];}
double rms(const std::vector<double>& v){double sum=0;for(double x:v)sum+=x*x;return v.empty()?0:std::sqrt(sum/v.size());}
struct Metrics{double rms,p95,countP95,nearRms;};
Metrics run(double amplitude,double freq,double noise,double lead,bool user,int render,double actual,int fps,double box=80){
    const double dt=1./fps,gain=.5202;
    ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;cfg.buckets.byClassId={Bucket::Aim};
    RecoveredPidConfig p;p.kpX=p.kpY=3;p.kiX=p.kiY=user?10:0;p.kdX=p.kdY=0;
    p.feedforwardX=p.feedforwardY=user?.03f:.009157509f;p.followX=p.followY=user?50:0;
    p.motionDelayMs=24;p.motionPixelsPerCountX=.5202f;p.motionPixelsPerCountY=.4487f;
    p.segmentEnabled=true;p.segment=4;p.smoothMaxPixel=416;p.deadzoneX=p.deadzoneY=2;p.maskY=true;p.leadHalfBox=float(lead);
    RecoveredAimController controller;controller.setConfig(cfg,p);runtime::MotionFeedbackWindow feedback;
    std::vector<Move> moves;std::deque<Image> queue;std::vector<double> error,counts,nearErrors;
    for(int k=0;k<fps*5;++k){
        const double t=k*dt;
        const double target=amplitude*std::sin(2*3.141592653589793*freq*std::clamp(t-.5,0.,3.5));
        double camera=0;for(const auto& m:moves)if(m.applied<=t+1e-9)camera+=m.n*gain;
        queue.push_back({t,target-camera+noise*std::sin(k*1.73),box+noise*std::sin(k*.73)});
        Image image{};bool ready=false;while(!queue.empty()&&queue.front().t<=t-.030+1e-9){image=queue.front();queue.pop_front();ready=true;}
        if(!ready)continue;
        auto stamp=[](double s){return 1000000+int64_t(std::llround(s*1e6));};
        ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=dt;in.frameIndex=in.captureSequence=k+1;
        in.nowUs=stamp(t);in.observationTimeUs=stamp(image.t);in.motionEventSum=feedback.sample(in.observationTimeUs,true,24);
        in.pendingMotionPx=feedback.pendingCorrection(in.observationTimeUs,24,.5202,.4487);
        in.candidates={{{320+image.x-image.width/2,260,image.width,120},0,.99}};
        const auto out=controller.update(in);
        if(out.counts.x){moves.push_back({std::ceil((t+actual)*render-1e-9)/render,out.counts.x});feedback.add({out.counts.x,0,in.nowUs,0});}
        if(t>=1&&t<4){error.push_back(std::abs(target-camera));counts.push_back(std::abs(double(out.counts.x)));}
        if(t>=4.5)nearErrors.push_back(target-camera);
    }
    return {rms(error),p95(error),p95(counts),rms(nearErrors)};
}
void check(bool ok,const char* reason){if(!ok){std::cerr<<"FAIL "<<reason<<'\n';std::exit(1);}}
void transitionChecks(){
    for(int fps:{120,240,480}){
        ManualLeadTransition lead;
        double value=0;
        for(int k=0;k<fps/2;++k)value=lead.update(20,40,40,1./fps);
        check(std::abs(value-20)<.01,"constant lead keeps its requested steady displacement");
        for(int k=0;k<int(.12*fps);++k)value=lead.update(0,40,40,1./fps,true);
        check(std::abs(value)<.5,"established lead unwinds after a stop without a long fixed-slew tail");
        for(int k=0;k<fps/2;++k)lead.update(20,40,40,1./fps);
        int frames=0;
        do{value=lead.update(-20,40,40,1./fps,false,frames==0);++frames;}while(value>0&&frames<fps);
        check(double(frames)/fps<.08,"reversed lead does not retain the old sign beyond 80ms");
        lead.reset();
        for(int k=0;k<fps/2;++k){
            const double previous=value;value=lead.update(k%2?-40:40,40,40,1./fps);
            check(std::abs(value)<3,"alternating full-confidence requests cannot throw the aimpoint across the box");
            if(k)check(std::abs(value-previous)<2.1,"small alternating lead remains continuous at every tested FPS");
        }
        check(lead.update(20,0,40,1./fps)==0,"turning lead off clears it immediately");
        lead.update(20,40,40,1./fps);
        check(lead.update(20,40,40,std::numeric_limits<double>::quiet_NaN())==0,"invalid timing cannot retain old lead");
        lead.update(20,40,40,1./fps);
        check(std::abs(lead.update(20,1,40,1./fps))<=1,"shrinking lead limit cannot leave a point outside the configured bound");
    }
    ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;cfg.buckets.byClassId={Bucket::Aim};
    RecoveredPidConfig p;p.kpX=3;p.leadHalfBox=1;p.motionDelayMs=-1;
    RecoveredAimController controller;controller.setConfig(cfg,p);
    ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=1./240;
    ControlOutput out;
    for(int k=0;k<60;++k){in.frameIndex++;in.candidates={{{280+double(k),260,80,120},0,.99}};out=controller.update(in);}
    check(out.controlAnchor.x>=out.anchor.x&&out.controlAnchor.x<=out.anchor.x+40,
          "moving target extra error stays within the cap, and may be zero when original correction is sufficient");
    in.candidates.clear();controller.update(in);
    in.candidates={{{280,260,80,120},0,.99}};out=controller.update(in);
    check(out.hasTarget&&std::abs(out.controlAnchor.x-out.anchor.x)<1e-9,"target loss and acquisition cannot inherit prior manual lead");
}
int main(){
    transitionChecks();int cases=0;
    for(int render:{120,240})for(double delay:{.020,.024,.028}){
        const auto r=run(3,4,.5,1,true,render,delay,240);
        check(r.rms<12&&r.p95<22&&r.countP95<16,"lead one with tiny repeated movements must not cause feedback-driven large shaking");
        check(r.nearRms<2,"small movements must settle after the target stops");
        ++cases;
    }
    for(int fps:{120,240,480})for(bool user:{false,true})for(double a:{0.,1.,3.,8.})for(double f:{1.,4.}){
        const auto r=run(a,f,.5,1,user,240,.024,fps);
        check(r.rms<std::max(1.5,3*a),"lead one stays bounded under small-motion reversals, frame rate and user FF/follow settings");
        check(r.nearRms<2,"lead one must hold without residual near-point oscillation after stopping");
        ++cases;
    }
    std::cout<<"PASS manual lead continuity, preserved steady displacement, stop/reversal/reset and "<<cases<<" small-motion delayed closed loops\n";
}
