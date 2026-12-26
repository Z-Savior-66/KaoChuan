#include "control/recovered_aim_controller.h"
#include "runtime/pid_runtime_state.h"
#include "isolation-reference/recovered_aim_controller.h"
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <set>

int checks=0;
void require(bool ok,const char* why) { ++checks;if(!ok){std::cerr<<"FAIL "<<why<<'\n';std::exit(1);} }
void near(double a,double b,const char* why) { require(std::isfinite(a)&&std::isfinite(b)&&std::abs(a-b)<1e-8,why); }

namespace control {
struct ControllerIsolationProbe {
    static void owners(RecoveredAimController& c) {
        auto distinct=[](const auto* a,const auto* b,const auto* d) {
            require(static_cast<const void*>(a)!=static_cast<const void*>(b)&&
                    static_cast<const void*>(a)!=static_cast<const void*>(d)&&
                    static_cast<const void*>(b)!=static_cast<const void*>(d),"each algorithm owns distinct state");
        };
#define DISTINCT(field) distinct(&c.classic_.field,&c.observed_.field,&c.classicTest_.field)
        DISTINCT(tracker_);DISTINCT(worldMemory_);DISTINCT(switchPolicy_);DISTINCT(pid_);
        DISTINCT(compensator_);DISTINCT(smithLead_);DISTINCT(leadError_);
        DISTINCT(observedVelocity_);DISTINCT(observedLeadMotion_);DISTINCT(observedLead_);DISTINCT(observedSmith_);
        DISTINCT(deadzoneX_);DISTINCT(deadzoneY_);DISTINCT(fov_);DISTINCT(selectedId_);
        DISTINCT(anchorMotion_);DISTINCT(regionCycle_);DISTINCT(macroCarry_);
#undef DISTINCT
    }
    static void warmInactive(RecoveredAimController& c,const ControllerConfig& cfg,const RecoveredPidConfig& pid) {
        auto warm=[&](auto& branch,int mode) {
            if(mode==c.algorithm())return;
            branch.setConfig(cfg,pid);
            for(int k=0;k<100;++k) {
                ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=1./240;
                in.nowUs=2000000+k*4167;in.observationTimeUs=in.nowUs-23000;
                in.candidates={{{220+30*std::sin(k*.07),270,45,90},0,.99}};
                in.motionEventSum={3,-2};branch.update(in);
            }
        };
        warm(c.classic_,0);warm(c.observed_,1);warm(c.classicTest_,2);
    }
};
}

template<class A,class B> void equal(const A& a,const B& b) {
    require(a.engaged==b.engaged&&a.hasTarget==b.hasTarget,"engagement parity");
    require(a.counts.x==b.counts.x&&a.counts.y==b.counts.y,"pre-split integer output parity");
    require(a.targetId==b.targetId&&a.targetClassId==b.targetClassId,"identity parity");
    require(int(a.idleReason)==int(b.idleReason)&&int(a.lockState)==int(b.lockState),"loss/reacquisition parity");
#define V(field) near(a.field.x,b.field.x,#field " X parity");near(a.field.y,b.field.y,#field " Y parity")
    V(anchor);V(controlAnchor);V(filteredCenter);V(trackedVelocity);V(error);V(followMotion);V(derivativeRaw);
#undef V
    near(a.leadApplied,b.leadApplied,"lead parity");near(a.leadRequested,b.leadRequested,"lead demand parity");
}

void streams() {
    for(int mode:{0,1,2})for(bool world:{false,true})for(int fps:{60,240}) {
        control::ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;
        cfg.buckets.byClassId={control::Bucket::Aim,control::Bucket::Aim};cfg.world.enabled=world;
        isolation_reference::ControllerConfig rc;rc.frameWidth=rc.frameHeight=rc.fovWidth=rc.fovHeight=640;
        rc.buckets.byClassId={isolation_reference::Bucket::Aim,isolation_reference::Bucket::Aim};rc.world.enabled=world;
        control::RecoveredPidConfig p;p.algorithm=mode;p.kpX=1.1f;p.kpY=.8f;
        p.kiX=p.kiY=.02f;p.kdX=p.kdY=.01f;p.feedforwardX=.025f;
        p.leadHalfBox=1;p.followX=.2f;p.motionDelayMs=23;p.motionPixelsPerCountX=p.motionPixelsPerCountY=.345f;
        isolation_reference::RecoveredPidConfig rp;
        rp.algorithm=mode;rp.kpX=p.kpX;rp.kpY=p.kpY;rp.kiX=rp.kiY=p.kiX;rp.kdX=rp.kdY=p.kdX;
        rp.feedforwardX=p.feedforwardX;rp.leadHalfBox=1;rp.followX=p.followX;rp.motionDelayMs=23;
        rp.motionPixelsPerCountX=rp.motionPixelsPerCountY=.345f;
        control::RecoveredAimController c;c.setConfig(cfg,p);
        control::ControllerIsolationProbe::owners(c);
        control::ControllerIsolationProbe::warmInactive(c,cfg,p);
        isolation_reference::RecoveredAimController reference;reference.setConfig(rc,rp);
        int64_t stamp=1000000;
        for(int k=0;k<1200;++k) {
            control::ControlInput in;isolation_reference::ControlInput ri;
            const double dt=(1+.1*std::sin(k*.31))/fps;stamp+=int64_t(std::llround(dt*1e6));
            in.cross={320,320};ri.cross={320,320};in.dtSec=ri.dtSec=dt;in.trackingDtSec=ri.trackingDtSec=dt;
            in.nowUs=ri.nowUs=stamp+30000;in.observationTimeUs=ri.observationTimeUs=stamp;
            in.captureSequence=ri.captureSequence=in.frameIndex=ri.frameIndex=k+1;
            const bool blank=k%127<4,stale=k%113==10;
            in.detectionFrameFresh=ri.detectionFrameFresh=!stale;
            in.detectionFresh=ri.detectionFresh=!blank&&!stale;
            in.crosshairFresh=ri.crosshairFresh=k%157!=2;
            in.autoFire=ri.autoFire=k%31<3;
            in.motionEventSum={3*std::sin(k*.2),std::cos(k*.1)};
            ri.motionEventSum={in.motionEventSum.x,in.motionEventSum.y};
            in.pendingMotionPx={2*std::cos(k*.15),std::sin(k*.07)};
            ri.pendingMotionPx={in.pendingMotionPx.x,in.pendingMotionPx.y};
            in.macro.predictionMs=ri.macro.predictionMs=10;
            if(!blank) {
                const double x=350+50*std::sin(k*.04),y=280+10*std::cos(k*.09);
                const int cls=k%211<180?0:1;
                in.candidates={{{x,y,30,80},cls,.95},{{450,285,35,85},0,.85}};
                for(const auto& a:in.candidates)ri.candidates.push_back({{a.box.x,a.box.y,a.box.w,a.box.h},a.classId,a.confidence});
            }
            if(k%89==0){c.resetCompensation();reference.resetCompensation();}
            if(k%107==0){c.resetPidAxes(false,true);reference.resetPidAxes(false,true);}
            equal(c.update(in),reference.update(ri));
        }
    }
    std::cout<<"PASS 14400 pre-split complete-controller steps; inactive branches cannot influence active output\n";
}

void switches() {
    for(int from:{0,1,2})for(int to:{0,1,2})if(from!=to) {
        control::RecoveredAimController c,fresh;control::ControllerConfig cfg;
        cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;cfg.buckets.byClassId={control::Bucket::Aim};
        control::RecoveredPidConfig p;p.algorithm=from;p.leadHalfBox=1;p.feedforwardX=.05f;
        c.setConfig(cfg,p);control::ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=.01;
        for(int k=0;k<40;++k){in.candidates={{{330.+k,280,30,80},0,.99}};c.update(in);}
        p.algorithm=to;c.setConfig(cfg,p);fresh.setConfig(cfg,p);
        for(int k=0;k<20;++k){in.candidates={{{350.+k,280,30,80},0,.99}};equal(c.update(in),fresh.update(in));}
    }
    std::cout<<"PASS all six algorithm transitions cold-start independent target/observer/PID chains\n";
}

void feedbackAndPath() {
    runtime::PidRuntimeState state;
    std::array<const void*,3> windows{},paths{};
    state.addMovement({8,0,1010000,0});
    for(int mode:{0,1,2}) {
        state.selectAlgorithm(mode);windows[mode]=&state.feedback();paths[mode]=&state.path();
        near(state.feedback().sample(1000000,true,23).x,0,"each feedback clock starts unseeded");
        near(state.feedback().pendingCorrection(1000000,23,.345,.345).x,2.76,"physical in-flight send facts survive mode changes");
        near(state.feedback().sample(1040000,true,23).x,8,"each mode consumes its own frame interval");
        near(state.feedback().sample(1040000,true,23).x,0,"duplicate frame cannot replay feedback");
        state.pathMaskX()=true;state.pathEnabled()=true;
    }
    require(std::set<const void*>(windows.begin(),windows.end()).size()==3,"three independent feedback window objects");
    require(std::set<const void*>(paths.begin(),paths.end()).size()==3,"three independent path objects");
    state.selectAlgorithm(0);
    require(!state.pathMaskX()&&!state.pathEnabled(),"parked path flags never resume");
    near(state.feedback().sample(1040000,true,23).x,0,"reactivation resets prior feedback cursor");
    state.resetFeedback();
    for(int mode:{0,1,2}){state.selectAlgorithm(mode);near(state.feedback().pendingCorrection(1000000,23,.345,.345).x,0,"full reset clears all physical-history copies");}
    state.selectAlgorithm(100);require(&state.feedback()==windows[0],"invalid algorithm falls back to classic");
    std::cout<<"PASS independent feedback/path state, frame clocks, switch resets and in-flight physical history\n";
}
int main(){streams();switches();feedbackAndPath();std::cout<<"PASS PID isolation: "<<checks<<" checks\n";}
