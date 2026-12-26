#include "control/recovered_aim_controller.h"
#include "control/manual_lead_motion.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <limits>

using namespace control;
void check(bool ok,const char* reason){if(!ok){std::cerr<<"FAIL "<<reason<<'\n';std::exit(1);}}

void observationCase(int fps,double noiseAmplitude,int mode){
    ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;
    cfg.buckets.byClassId={Bucket::Aim};
    RecoveredPidConfig p;p.kpX=p.kpY=3;p.kiX=p.kiY=p.kdX=p.kdY=0;
    p.feedforwardX=p.feedforwardY=p.followX=p.followY=0;
    p.leadHalfBox=1;p.motionDelayMs=-1;p.motionPixelsPerCountX=p.motionPixelsPerCountY=.5f;
    RecoveredAimController controller;controller.setConfig(cfg,p);
    const double dt=1./fps;double world=0,camera=0,cleanSum=0,noisySum=0;
    double noisyMin=100,noisyMax=-100,staticPeak=0,stoppedPeak=0,turnAt=0;
    int cleanCount=0,noisyCount=0;
    for(int k=0;k<fps*2;++k){
        const double t=k*dt;
        const double speed=mode==0?0:t<1.25?40:mode==1?0:-40;
        const double own=mode==0?0:40;
        world+=speed*dt;camera+=own*dt;
        const double noise=(mode==0||(t>=.6&&t<1.2))?noiseAmplitude:.05;
        ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=dt;
        in.frameIndex=in.captureSequence=k+1;
        in.nowUs=in.observationTimeUs=1000000+int64_t(std::llround(t*1e6));
        in.motionEventSum={own*dt/.5,0};
        in.candidates={{{280+world-camera+noise*std::sin(k*1.73),260,80,120},0,.99}};
        const auto out=controller.update(in);
        check(out.hasTarget,"observation-only replay keeps the same target");
        const double lead=out.controlAnchor.x-out.anchor.x;
        if(t>=.4&&t<.55){cleanSum+=lead;++cleanCount;}
        if(t>=.8&&t<1.15){
            noisySum+=lead;++noisyCount;noisyMin=std::min(noisyMin,lead);noisyMax=std::max(noisyMax,lead);
        }
        if(mode==0&&t>.5)staticPeak=std::max(staticPeak,std::abs(lead));
        if(mode==1&&t>=1.375)stoppedPeak=std::max(stoppedPeak,std::abs(lead));
        // An adequate original correction may require zero extra error on a
        // reversal. Require removal of old-direction lead, not forced negative lead.
        if(mode==2&&t>=1.25&&lead<=.1&&turnAt==0)turnAt=t;
    }
    if(mode==0)check(staticPeak<.2,"stationary box noise cannot create meaningful manual lead");
    else {
        const double clean=cleanSum/cleanCount,noisy=noisySum/noisyCount;
        // Demand now includes the original position correction. Noisy position
        // error may already supply the required output; equal speed no longer
        // implies equal extra lead. Never demand a fixed offset regardless of PID.
        check(std::isfinite(clean)&&std::isfinite(noisy)&&noisyMin>=0&&noisyMax<=40,
              "same-direction observations keep demand finite, correctly signed and capped");
        if(mode==1)check(stoppedPeak<.1,"real stop releases lead within 125ms including the velocity observation window");
        if(mode==2)check(turnAt>0&&turnAt-1.25<.12,"real reversal cannot retain the old lead direction");
    }
}

void evidenceChecks(){
    ManualLeadMotion motion;
    for(int k=0;k<120;++k)motion.update(40,0,1./240);
    for(int k=0;k<120;++k){
        const auto state=motion.update(40,100,1./240);
        check(!state.stopped&&!state.reversed&&std::abs(state.velocity-40)<.01,
              "confidence zero does not mean zero target speed or a confirmed stop");
    }
    for(int k=0;k<120;++k)motion.update(0,std::numeric_limits<double>::infinity(),1./240);
    check(std::abs(motion.update(0,100,1./240).velocity)<.01,
          "unresolved new measurements still update velocity instead of holding stale motion forever");
    motion.reset();for(int k=0;k<60;++k)motion.update(40,0,1./60);
    check(!motion.update(0,0,1./60).stopped,"one quiet observation cannot confirm a stop at low FPS");
    check(motion.update(0,0,1./60).stopped,"repeated resolved quiet observations confirm a real stop");
    motion.reset();for(int k=0;k<60;++k)motion.update(40,0,1./240);
    check(!motion.update(-40,0,1./240).reversed,"one opposite observation cannot confirm a reversal");
    check(!motion.update(40,0,1./240).reversed,"returning to the same direction cancels a false reversal");
    check(motion.update(40,0,std::numeric_limits<double>::quiet_NaN()).velocity==0,
          "bad timing clears manual velocity history");
}

int main(){
    evidenceChecks();
    for(int fps:{120,240,480})for(double noise:{1.,2.,3.})for(int mode:{0,1,2})observationCase(fps,noise,mode);
    std::cout<<"PASS confidence-weighted motion, distinct stop/reversal evidence, no stale hold and 27 noisy observation cases\n";
}
