#include "control/recovered_aim_controller.h"
#include "classic_reference/recovered_pid.h"
#include "observed_reference/recovered_aim_controller.h"
#include <cmath>
#include <cstdlib>
#include <iostream>

using namespace control;
int checks = 0;
void require(bool ok, const char* why) { ++checks; if (!ok) { std::cerr << "FAIL: " << why << '\n'; std::exit(1); } }
void near(double a, double b, double tolerance, const char* why) {
    if (std::abs(a-b)>tolerance) std::cerr << "actual=" << a << " reference=" << b << '\n';
    require(std::isfinite(a) && std::isfinite(b) && std::abs(a-b)<=tolerance, why);
}
template<class P> void tune(P& p) {
    p.kpX=.6f; p.kpY=.4f; p.kiX=.03f; p.kiY=.02f; p.kdX=.04f; p.kdY=.03f;
    p.feedforwardX=.01f; p.feedforwardY=.008f;
    p.deadzoneX=3; p.deadzoneY=4; p.smoothMaxPixel=50;
}
template<class A, class B> void sameStep(const A& a, const B& b) {
    require(a.counts.x==b.counts.x && a.counts.y==b.counts.y, "historical integer output parity");
#define VECTOR(field) near(a.field.x,b.field.x,1e-6,"historical " #field " X"); near(a.field.y,b.field.y,1e-6,"historical " #field " Y")
    VECTOR(pid); VECTOR(afterDeadzone); VECTOR(beforeRounding); VECTOR(carry);
    VECTOR(integral); VECTOR(derivativeRaw); VECTOR(feedforward); VECTOR(saturation);
#undef VECTOR
}
void historicalPid() {
    for(int mode : {0,1,2}) for(int fps : {30,60,120,240,480}) for(float gain : {.25f,.91f,2.5f}) {
        RecoveredPidConfig p; tune(p); p.algorithm=mode; p.motionPixelsPerCountX=p.motionPixelsPerCountY=gain;
        RecoveredPid live; live.setConfig(p);
        classic_reference::RecoveredPidConfig cp; tune(cp); cp.motionPixelsPerCountX=cp.motionPixelsPerCountY=gain;
        classic_reference::RecoveredPid classic; classic.setConfig(cp);
        observed_reference::RecoveredPidConfig op; tune(op); op.motionPixelsPerCountX=op.motionPixelsPerCountY=gain;
        observed_reference::RecoveredPid observed; observed.setConfig(op);
        for(int frame=0;frame<600;++frame) {
            const double dt=(1.+.15*std::sin(frame*.13))/fps;
            const Vec2 error{80*std::sin(frame*.07),30*std::cos(frame*.11)};
            const Vec2 velocity{300*std::cos(frame*.03),100*std::sin(frame*.05)};
            const Vec2 measured{40*std::sin(frame*.021),20*std::cos(frame*.04)};
            if(frame%97==0) {live.resetAxes(true,true);classic.resetAxes(true,true);observed.resetAxes(true,true);}
            if(frame%131==0) {live.resetIntegral();classic.resetIntegral();observed.resetIntegral();}
            const bool hx=frame%71<4, hy=frame%89<5;
            RecoveredPidDynamics dynamics{measured};
            const auto result=live.update(error,velocity,dt,hx,hy,&dynamics);
            if(mode==1) {
                observed_reference::RecoveredPidDynamics d{{measured.x,measured.y}};
                sameStep(result,observed.update({error.x,error.y},{velocity.x,velocity.y},dt,hx,hy,&d));
            } else sameStep(result,classic.update({error.x,error.y},{velocity.x,velocity.y},dt,hx,hy));
        }
    }
    std::cout << "PASS 27000 historical PID steps: classic/test = 4fd463e, observed = 74cc2e1\n";
}
void observedController() {
    for(int fps : {60,240}) for(float strength : {0.f,.5f,1.f}) {
        ControllerConfig c; c.frameWidth=c.frameHeight=640;c.fovWidth=c.fovHeight=640;c.buckets.byClassId={Bucket::Aim};
        observed_reference::ControllerConfig rc;rc.frameWidth=rc.frameHeight=640;rc.fovWidth=rc.fovHeight=640;
        rc.buckets.byClassId={observed_reference::Bucket::Aim};
        RecoveredPidConfig p;tune(p);p.algorithm=1;p.leadHalfBox=strength;p.followX=.2f;p.motionDelayMs=20;
        observed_reference::RecoveredPidConfig rp;tune(rp);rp.leadHalfBox=strength;rp.followX=.2f;rp.motionDelayMs=20;
        RecoveredAimController live;live.setConfig(c,p);
        observed_reference::RecoveredAimController reference;reference.setConfig(rc,rp);
        for(int frame=0;frame<400;++frame) {
            const double x=350+45*std::sin(frame*.02),y=320+20*std::cos(frame*.03),dt=1./fps;
            ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=dt;in.frameIndex=frame+1;
            in.observationTimeUs=1000000+int64_t(frame*dt*1e6);in.nowUs=in.observationTimeUs+7000;
            in.candidates={{{x-20,y-40,40,80},0,.9}};in.motionEventSum={.5*std::sin(frame*.04),0};
            in.pendingMotionPx={3*std::cos(frame*.015),0};in.macro.predictionMs=10;
            observed_reference::ControlInput ri;ri.cross={320,320};ri.dtSec=ri.trackingDtSec=dt;ri.frameIndex=in.frameIndex;
            ri.observationTimeUs=in.observationTimeUs;ri.nowUs=in.nowUs;ri.candidates={{{x-20,y-40,40,80},0,.9}};
            ri.motionEventSum={in.motionEventSum.x,0};ri.pendingMotionPx={in.pendingMotionPx.x,0};ri.macro.predictionMs=10;
            const auto a=live.update(in);const auto b=reference.update(ri);
            require(a.counts.x==b.counts.x && a.counts.y==b.counts.y,"26 October complete controller output");
            near(a.controlAnchor.x,b.controlAnchor.x,1e-8,"26 October manual/macro/Smith/follow lead X");
            near(a.controlAnchor.y,b.controlAnchor.y,1e-8,"26 October lead Y");
            near(a.trackedVelocity.x,b.trackedVelocity.x,1e-8,"26 October observation velocity");
        }
    }
    std::cout<<"PASS 2400 full observed-controller steps against 74cc2e1, including lead/FF/Smith/follow\n";
}
void ffPullback() {
    for(int fps:{60,120,240,480}) for(float amount:{.25f,.5f,1.f}) {
        double oldPeak=0;
        for(int mode:{0,2}) {
            RecoveredPidConfig p;p.algorithm=mode;p.kpX=.1f;p.kiX=p.kiY=p.kdX=p.kdY=0;
            p.feedforwardX=.1f;p.deadzoneX=p.deadzoneY=0;p.leadHalfBox=amount;p.motionPixelsPerCountX=1;p.smoothMaxPixel=1000;
            RecoveredPid pid;pid.setConfig(p);LeadErrorBuilder builder;
            double center=0;int64_t stamp=1000000;const double dt=1./fps;
            auto step=[&](double motion,double ff,bool fresh=true) {center+=motion*dt;stamp+=int64_t(std::llround(dt*1e6));
                return builder.update(center,0,80,stamp,dt,dt,fresh,{}, {ff,0},pid);};
            step(0,0);LeadErrorBuilder::Result r;
            for(int i=0;i<40;++i)r=step(400,0);
            const double established=r.applied;require(established>0,"P+FF-only case establishes lead");
            for(int i=0;i<60;++i)r=step(400,400);
            if(mode==0) {oldPeak=established;near(r.applied,0,1e-8,"classic reproduces FF-driven lead collapse");}
            else {
                near(r.applied,established,1e-8,"test lead survives FF estimate catching up with unchanged P/F settings");
                for(int i=0;i<60;++i)near(step(400,i%2?400:0).applied,established,1e-8,"FF oscillation cannot retract reference");
                for(int i=0;i<10;++i)r=step(0,400);near(r.applied,0,1e-8,"real stop releases test lead");
                for(int i=0;i<20;++i)r=step(-400,-400);require(r.applied<0,"real reversal establishes opposite lead");
                near(step(-400,-400,false).applied,0,0,"stale image releases test lead");
                p.leadHalfBox=0;pid.setConfig(p);near(step(-400,-400).applied,0,0,"zero lead is disabled");
            }
        }
        std::cout<<"P/F-only pullback replay fps="<<fps<<" lead="<<amount<<" classic_drop="<<oldPeak<<" test_ff_drop=0\n";
    }
    std::cout<<"PASS pullback reproduced with I=D=follow=0; experimental reference independent of FF authority\n";
}
void closedLoopPF() {
    for(int fps:{60,120,240,480})for(float amount:{.25f,.5f,1.f}) {
        ControllerConfig c;c.frameWidth=c.frameHeight=c.fovWidth=c.fovHeight=640;c.buckets.byClassId={Bucket::Aim};
        RecoveredPidConfig p;p.algorithm=2;p.kpX=.6f;p.kiX=p.kiY=p.kdX=p.kdY=0;
        p.feedforwardX=float(3./fps);p.deadzoneX=p.deadzoneY=0;p.leadHalfBox=amount;
        p.motionPixelsPerCountX=1;p.smoothMaxPixel=100;p.maskY=true;
        RecoveredAimController ctl;ctl.setConfig(c,p);
        const double dt=1./fps,speed=400;double camera=0,world=350,own=0,minLead=100,maxLead=0,minOffset=100,maxOffset=-100;
        ControlOutput out;
        for(int frame=0;frame<fps*4;++frame) {
            if(frame<fps*3)world+=speed*dt;
            ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=dt;in.frameIndex=frame+1;
            in.observationTimeUs=1000000+int64_t(std::llround(frame*dt*1e6));in.nowUs=in.observationTimeUs;
            in.motionEventSum={own,0};in.candidates={{{world-camera-40,280,80,80},0,.99}};
            out=ctl.update(in);
            if(frame>fps&&frame<fps*3) {
                minLead=std::min(minLead,out.leadApplied);maxLead=std::max(maxLead,out.leadApplied);
                minOffset=std::min(minOffset,320-(world-camera));maxOffset=std::max(maxOffset,320-(world-camera));
            }
            own=out.counts.x;camera+=own;
        }
        require(minLead>0&&maxLead-minLead<1e-5,"closed-loop motion retains a stable test lead with only P+F");
        require(minOffset>0&&maxOffset-minOffset<4,"P+F keeps its ahead-of-center landing reference");
        near(out.leadApplied,0,1e-8,"closed-loop stop releases reference despite residual FF");
        std::cout<<"P/F closed loop fps="<<fps<<" setting="<<amount<<" lead="<<minLead<<" offset_range="<<minOffset<<".."<<maxOffset<<'\n';
    }
    std::cout<<"PASS 12 P/F-only closed loops: sustained lead, quantized motion and actual stop\n";
}
void switches() {
    RecoveredPidConfig p;tune(p);RecoveredPid live;live.setConfig(p);
    for(int from:{0,1,2})for(int to:{0,1,2})if(from!=to) {
        p.algorithm=from;live.setConfig(p);for(int i=0;i<20;++i)live.update({30,-20},{100,50},.01);
        p.algorithm=to;live.setConfig(p);RecoveredPid fresh;fresh.setConfig(p);
        RecoveredPidDynamics d{{5,8}};sameStep(live.update({4,7},{50,30},.01,false,false,&d),fresh.update({4,7},{50,30},.01,false,false,&d));
    }
    for(int value:{-1,4,100}) {p.algorithm=value;live.setConfig(p);require(live.config().algorithm==0,"unknown algorithm falls back to classic");}
    std::cout<<"PASS three-way switches clear old state and invalid modes preserve compatibility\n";
}
void repeatedTargets() {
    for(int mode:{0,1,2})for(int fps:{60,240}) {
        ControllerConfig c;c.frameWidth=c.frameHeight=c.fovWidth=c.fovHeight=640;c.buckets.byClassId={Bucket::Aim};
        RecoveredPidConfig p;p.algorithm=mode;p.kpX=1;p.kiX=p.kiY=p.kdX=p.kdY=0;p.deadzoneX=p.deadzoneY=0;
        RecoveredAimController ctl;ctl.setConfig(c,p);ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=1./fps;
        const auto tick=[&](){++in.frameIndex;in.observationTimeUs=1000000+int64_t(std::llround(in.frameIndex*in.dtSec*1e6));return ctl.update(in);};
        for(int round=0;round<5;++round) {
            in.detectionFresh=true;in.detectionFrameFresh=true;in.crosshairFresh=true;
            in.candidates={{{350,280,40,80},0,.99}};
            const auto first=tick();require(first.engaged&&first.counts.x>0,"every mode responds on first result after a blank interval");
            for(int i=0;i<8;++i)tick();
            in.detectionFresh=false;in.candidates.clear();
            for(int i=0;i<20;++i) {in.crosshairFresh=i%2==0;require(!tick().engaged,"fresh empty image never moves in any mode");}
        }
    }
    std::cout<<"PASS all three modes retain fresh-empty loss handling and immediate repeated-target acquisition\n";
}
int main(){historicalPid();observedController();ffPullback();closedLoopPF();switches();repeatedTargets();std::cout<<"PASS PID modes: "<<checks<<" checks\n";}
