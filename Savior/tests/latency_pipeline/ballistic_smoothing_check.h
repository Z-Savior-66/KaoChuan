#pragma once
#include "ballistic-smoothing-reference/before_smoothing.h"
#include <fstream>

// Paired synthetic observations, not measurements of a game or device.
void smoothing(const char* csvPath){
    using namespace control;
    std::ofstream csv;if(csvPath)csv.open(csvPath);
    if(csv)csv<<"scenario,frame,old_lead_px,new_lead_px,old_time_ms,new_time_ms,new_flags\n";
    RecoveredPidConfig p;p.algorithm=3;p.ballisticMaxOffsetPercent=100;
    for(int fps:{60,120,240,480})for(int scenario=0;scenario<3;++scenario){
        BallisticLead after;BallisticLeadBeforeSmoothing before;
        BallisticLead::Result r;BallisticLeadBeforeSmoothing::Result old;
        const double speed=scenario==0?8:scenario==1?60:120;
        const double noise=scenario==0?0:scenario==1?4:8;
        double minimum=1e9,maximum=-1e9;int oldCollapsed=0;
        for(int k=0;k<fps*3;++k){
            // Hold screen position with known, successfully sent camera motion.
            const Box box{300+(k%2?noise:-noise),250,8,16};
            const Vec2 camera{speed/fps,0};const int64_t stamp=1000000+int64_t(k*1000000./fps);
            r=after.update(box,camera,640,640,p,1./fps,stamp,true);
            old=before.update(box,camera,640,640,p,1./fps,stamp,true);
            if(csv)csv<<"uncertain-"<<fps<<'-'<<scenario<<','<<k<<','<<old.applied<<','<<r.applied<<','<<old.predictionMs<<','<<r.predictionMs<<','<<r.flags<<'\n';
            if(k>fps){minimum=std::min(minimum,r.applied);maximum=std::max(maximum,r.applied);oldCollapsed+=std::abs(old.applied)<.01;
                near(r.predictionMs,750,"low confidence does not erase prediction time");}
        }
        check(oldCollapsed>fps,"original predictor reproduces continuous-motion collapse");
        check(minimum>.95*speed*.75&&maximum<1.05*speed*.75,"continuous noisy/low-speed far motion retains appropriate lead");
        std::cout<<"PAIR uncertain fps="<<fps<<" speed="<<speed<<" old="<<old.applied<<" new_min="<<minimum<<" new_max="<<maximum<<'\n';
    }
    for(int fps:{60,120,240,480}){
        BallisticLead lead;double minimum=1e9,maximum=0;
        for(int k=0;k<fps*4;++k){
            const auto r=lead.update({std::round(280+8.*k/fps),250,4,8},{},640,640,p,1./fps,1000000+int64_t(k*1000000./fps),true);
            if(csv)csv<<"quantized-"<<fps<<','<<k<<",,"<<r.applied<<",,"<<r.predictionMs<<','<<r.flags<<'\n';
            if(k>fps){minimum=std::min(minimum,r.applied);maximum=std::max(maximum,r.applied);}
        }
        std::cout<<"QUANTIZED fps="<<fps<<" min="<<minimum<<" max="<<maximum<<'\n';
        check(minimum>2.5&&maximum<10,"integer-pixel distant motion retains nonzero bounded lead");
    }
    BallisticLead lead;BallisticLeadBeforeSmoothing before;BallisticLead::Result r;
    int64_t stamp=1000000;auto step=[&](double speed,Box box=Box{300,250,8,16}){
        stamp+=5000;return lead.update(box,{speed*.005,0},640,640,p,.005,stamp,true);};
    for(int k=0;k<300;++k)r=step(100);
    const double established=r.applied;
    for(int k=0;k<8;++k)r=step(0);
    check(r.applied>established*.5,"brief apparent stop does not rapidly pull to center");
    for(int k=0;k<50;++k)r=step(100);
    std::cout<<"REBUILD applied="<<r.applied<<" established="<<established<<'\n';
    check(r.applied>established*.95,"lead promptly rebuilds after brief disturbance");
    for(int k=0;k<200;++k)r=step(0);
    check(std::abs(r.applied)<.05,"sustained real stop still converges to center");
    for(int k=0;k<300;++k)r=step(100);
    for(int k=0;k<200;++k){const double previous=r.applied;r=step(-100);
        check(std::abs(r.applied-previous)<12,"reversal changes continuously without a reset jump");}
    near(r.applied,-75,"sustained reversal establishes opposite lead",.1);
    lead.reset();stamp=1000000;BallisticLeadBeforeSmoothing::Result old;
    for(int k=0;k<500;++k){
        const Box box{300,k<200?250.:-2.,8,16};r=step(100,box);
        old=before.update(box,{.5,0},640,640,p,.005,stamp,true);
    }
    check(std::abs(old.applied)<.01,"original cropped-scale timeout reproduced");
    near(r.applied,75,"cropped target retains last complete scale",.01);
    check(r.flags&BallisticLead::ScaleUncertain,"retained cropped scale is visible in diagnostics");
    for(int k=0;k<400;++k)r=step(100,{300,250,80,160});
    near(r.applied,8,"coming closer smoothly reduces forecast rather than sticking at far lead",.01);

    // Short gaps return no forecast/output; same-target resumption accounts for
    // camera movement during the gap. A long gap or explicit reset starts clean.
    lead.reset();for(int k=0;k<300;++k)r=step(100);
    for(int k=0;k<2;++k){stamp+=5000;r=lead.update({300,250,8,16},{.5,0},640,640,p,.005,stamp,false);near(r.applied,0,"missing frame provides no forecast");}
    r=step(100);near(r.applied,75,"short gap resumes accumulated camera motion",.01);
    stamp+=200000;lead.pause({20,0},.2,stamp);r=step(100);near(r.applied,0,"long gap clears stale velocity and lead");
    for(int k=0;k<300;++k)r=step(100);
    // Repeated stale timestamps must not extend the life of the previous image
    // when the caller falls back to a small control dt on eventual recovery.
    for(int k=0;k<50;++k)lead.pause({},.005,stamp);
    stamp+=200000;r=step(100);near(r.applied,0,"capture timestamp expires history despite fallback small dt");
    check(r.restarted,"long stamped gap reports history reset to controller");
    for(int k=0;k<300;++k)r=step(100);
    lead.reset();r=step(100);near(r.applied,0,"explicit deactivation cannot retain lead");
    std::cout<<"PASS paired low-confidence/quantization/cropping reproduction, continuous stop/reversal, near/far and brief-gap recovery\n";
}

void smoothingController(){
    using namespace control;
    ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;cfg.buckets.byClassId={Bucket::Aim};
    RecoveredPidConfig p;p.algorithm=3;p.ballisticMaxOffsetPercent=100;
    RecoveredAimController c;c.setConfig(cfg,p);ControlOutput out;int64_t stamp=1000000;
    auto frame=[&](bool visible,double speed=100){ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=.01;
        in.nowUs=in.observationTimeUs=stamp+=10000;in.frameIndex=stamp/10000;in.captureSequence=in.frameIndex;
        in.detectionFrameFresh=true;in.detectionFresh=visible;in.motionEventSum={speed*.01/p.motionPixelsPerCountX,0};
        if(visible)in.candidates={{{316,300,8,16},0,.99}};
        return c.update(in);};
    for(int k=0;k<200;++k)out=frame(true);
    const int target=out.targetId;const double established=out.leadApplied;
    for(int k=0;k<2;++k){out=frame(false);check(!out.hasTarget&&out.counts.x==0&&out.counts.y==0,"controller suppresses output during blank frames");}
    out=frame(true);check(out.targetId==target,"same target retained across two blank frames");
    near(out.leadApplied,established,"controller resumes same-target lead",.1);
    for(int k=0;k<3;++k)out=frame(false);
    out=frame(true);near(out.leadApplied,0,"three-frame lost selection starts new lead");

    for(float kp:{.4f,1.2f})for(float ff:{0.f,.2f})for(float follow:{0.f,.5f}){
        p.kpX=kp;p.feedforwardX=ff;p.followX=follow;c.reset();c.setConfig(cfg,p);
        for(int k=0;k<200;++k)out=frame(true);
        near(out.leadApplied,75,"P/FF/follow cannot consume ballistic forecast",.01);
        check(out.followStateX!=FollowCompensator::ErrorReversed,"new follow does not hard-clear on maneuver");
    }
    p.kpX=.4f;p.feedforwardX=0;p.followX=.5f;c.reset();c.setConfig(cfg,p);
    for(int k=0;k<200;++k)out=frame(true);
    const double followOffset=out.controlAnchor.x-out.anchor.x-out.leadApplied;
    check(followOffset>5,"nonzero learned follow offset for pause check");
    for(int k=0;k<2;++k)frame(false);
    out=frame(true);
    check(out.controlAnchor.x-out.anchor.x-out.leadApplied>followOffset*.9,"brief gap preserves learned ballistic follow offset too");
    for(int k=0;k<70;++k){out=frame(true,0);check(out.followStateX!=FollowCompensator::ErrorReversed,"stop never hard-clears ballistic follow");}
    for(int k=0;k<70;++k){out=frame(true,-100);check(out.followStateX!=FollowCompensator::ErrorReversed,"reversal never hard-clears ballistic follow");}
    for(int k=0;k<200;++k)out=frame(true);
    stamp+=150000;out=frame(true);
    near(out.leadApplied,0,"timestamp gap resets full-controller prediction");
    near(out.controlAnchor.x-out.anchor.x,0,"timestamp gap also clears expired follow offset");

    // Idealized one-step feedback loop. Counts move the next observation; test
    // that catching the predicted point does not consume its ballistic offset.
    // This is not a model of real USB/game/capture latency or projectile hits.
    int loops=0;
    for(int fps:{60,120,240,480})for(float kp:{.4f,.8f})for(float ff:{0.f,.04f})for(float follow:{0.f,.3f})for(double height:{16.,64.,256.}){
        p.kpX=kp;p.feedforwardX=ff;p.followX=follow;p.deadzoneX=0;p.motionDelayMs=-1;
        c.reset();c.setConfig(cfg,p);double camera=0,lastCount=0;const double speed=100;
        const double expected=speed*std::min(.75,.020/(height/640));double minimum=1e9,maximum=-1e9;
        for(int k=0;k<fps*3;++k){
            camera+=lastCount*p.motionPixelsPerCountX;
            ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=1./fps;
            in.nowUs=in.observationTimeUs=1000000+int64_t(k*1000000./fps);
            in.motionEventSum={lastCount,0};in.frameIndex=in.captureSequence=k+1;
            in.candidates={{{320+speed*k/fps-camera-4,250,8,height},0,.99}};
            out=c.update(in);lastCount=out.counts.x;
            check(out.hasTarget,"closed-loop target remains selected");
            if(k>fps){minimum=std::min(minimum,out.leadApplied);maximum=std::max(maximum,out.leadApplied);}
        }
        check(minimum>.98*expected&&maximum<1.02*expected,"lead remains at moving prediction after P/FF catch up");++loops;
    }
    std::cout<<"PASS "<<loops<<" near/mid/far P/FF/follow feedback loops at 60/120/240/480 Hz\n";
    std::cout<<"PASS full controller gap output gates, target identity and P/FF/follow-independent lead\n";
}
