#include "control/recovered_aim_controller.h"
#include "runtime/motion_feedback_window.h"
#include <cmath>
#include <cstdlib>
#include <iostream>
using namespace control;
void check(bool ok,const char* why){if(!ok){std::cerr<<"FAIL: "<<why<<'\n';std::exit(1);}}
void near(double a,double b,double eps,const char* why){check(std::abs(a-b)<=eps,why);}
RecoveredPidConfig tune(){
    RecoveredPidConfig p;p.kpX=p.kpY=.6f;p.kiX=p.kiY=p.kdX=p.kdY=0;
    p.deadzoneX=p.deadzoneY=0;p.smoothMaxPixel=12;return p;
}
void originalOutput(){
    for(int fps:{30,60,120,240})for(float gain:{.25f,.91f,2.5f}){
        auto p=tune();p.motionPixelsPerCountX=gain;RecoveredPid pid;pid.setConfig(p);
        const auto out=pid.update({30,0},{},1./fps);
        near(out.beforeRounding.x,4,1e-6,"original per-update clipping and segment division are independent of FPS and calibration");
        check(out.counts.x==4&&out.saturation.x==1,"original count output and saturation are restored");
    }
    auto p=tune();p.kpX=0;p.feedforwardX=.1f;RecoveredPid ff;ff.setConfig(p);
    near(ff.update({0,0},{30,0},.01).beforeRounding.x,1,1e-6,"original FF uses tracked velocity without elapsed-time output scaling");
    p=tune();p.kpX=1;RecoveredPid carry;carry.setConfig(p);int total=0;
    for(int i=0;i<3;++i)total+=carry.update({1,0},{},.01).counts.x;
    check(total==1,"sub-count output carries between updates");
    p.kpX=2;carry.setConfig(p);
    check(carry.update({30,0},{},.01).counts.x==0,"changing KpX skips one original send");
    check(carry.update({30,0},{},.01).counts.x==4,"output resumes after the skipped send");
    std::cout<<"PASS restored output units, FF, limit, carry and live Kp update\n";
}
void originalDerivative(){
    auto p=tune();p.kpX=0;p.kdX=.12f;RecoveredPid pid;pid.setConfig(p);pid.resetAxes(true,true);
    near(pid.update({10,0},{},.01).derivativeRaw.x,0,1e-6,"axis reset seeds the next error");
    near(pid.update({20,0},{},.01).derivativeRaw.x,120,1e-4,"D differentiates the actual requested aim error again");
    near(pid.update({10,0},{},.02).derivativeRaw.x,-60,1e-4,"original D follows reversal and dt");
    const auto held=pid.update({10,0},{100,0},.01,true,false);
    check(held.counts.x==0&&held.integral.x==0&&held.carry.x==0,"hard deadzone suppresses the complete axis");
    near(pid.update({30,0},{},.01).derivativeRaw.x,0,1e-6,"deadzone exit reseeds the derivative");
    std::cout<<"PASS error-based D, reset seeding and hard deadzones\n";
}
void originalTracking(){
    const Candidate target{{100,100,20,40},0,.9};
    for(double dt:{1./30,1./240}){
        RecoveredDualTracker tracker;const int first=tracker.update({target},dt)[0].id;
        for(int i=0;i<2;++i)check(tracker.update({},dt).empty(),"missing observations never become aim candidates");
        check(tracker.update({target},dt)[0].id==first,"two missed frames retain the old track");
        for(int i=0;i<4;++i)tracker.update({},dt);
        check(tracker.update({target},dt)[0].id!=first,"old track expiry uses missed frames again");
    }
    ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=640;cfg.fovWidth=cfg.fovHeight=640;cfg.buckets.byClassId={Bucket::Aim};
    auto p=tune();p.leadHalfBox=1;RecoveredAimController ctl;ctl.setConfig(cfg,p);
    ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=.01;
    double lastLead=0;
    for(int i=0;i<30;++i){in.frameIndex++;in.observationTimeUs+=10000;in.candidates={{{340+i*2.,300,20,40},0,.9}};
        const auto out=ctl.update(in);check(out.hasTarget,"original tracker acquires moving target");
        const double lead=out.controlAnchor.x-out.anchor.x;
        check(lead>=0&&lead<=10,"continuous lead remains within the configured half-box offset");
        lastLead=lead;
    }
    near(lastLead,0,.01,
         "large existing correction already supplies tracking authority; no extra lead");
    in.detectionFresh=false;in.candidates.clear();check(!ctl.update(in).engaged,"stale detection pauses output");
    std::cout<<"PASS frame-based loss handling, continuous lead bounds and stale-image gating\n";
}
void originalFeedback(){
    runtime::MotionFeedbackWindow legacy;legacy.add({2,0,992000,0});legacy.add({1,0,992000,1});
    near(legacy.sample(1000000,true).x,1.7,1e-9,"legacy feedback restores source-sensitive small-move weighting");
    near(legacy.sample(1000000,true).x,0,0,"feedback does not replay a duplicate timestamp");
    runtime::MotionFeedbackWindow calibrated;calibrated.sample(1000000,true,20);
    calibrated.add({3,0,995000,0});calibrated.add({2,0,1005000,1});
    near(calibrated.sample(1020000,true,20).x,3,0,"calibrated interval retains complete counts");
    near(calibrated.sample(1040000,true,20).x,2,0,"calibrated delay keeps consecutive frame alignment");
    std::cout<<"PASS original feedback window and calibrated alignment\n";
}
int main(){originalOutput();originalDerivative();originalTracking();originalFeedback();}
