#pragma once

void ballisticXY(){
    using namespace control;
    // The new actuator preserves the old P/FF/count math below its explicit
    // velocity ceiling; the stability guard must not shrink a geometric error.
    for(float kp:{0.f,.4f,2.f})for(float dz:{0.f,5.f})for(float ff:{0.f,.005f}){
        RecoveredPidConfig p;p.algorithm=3;p.kpX=p.kpY=kp;p.deadzoneX=p.deadzoneY=dz;
        p.feedforwardX=p.feedforwardY=ff;p.kiX=p.kiY=p.kdX=p.kdY=0;
        RecoveredPid old;BallisticPid next;old.setConfig(p);next.setConfig(p);
        for(int k=0;k<400;++k){
            const Vec2 e{30*std::sin(k*.131),20*std::cos(k*.173)},v{70*std::cos(k*.11),-25*std::sin(k*.073)};
            const bool hx=k%71<3,hy=k%43<2;
            const auto a=old.update(e,v,.005,hx,hy),b=next.update(e,v,.005,hx,hy);
            check(a.counts.x==b.counts.x&&a.counts.y==b.counts.y,"unlimited ballistic P/FF preserves integer output");
            near(a.afterDeadzone.x,b.afterDeadzone.x,"unscaled real-error deadzone X");
            near(a.afterDeadzone.y,b.afterDeadzone.y,"unscaled real-error deadzone Y");
            check(b.integral.norm()==0&&b.derivativeRaw.norm()==0,"new actuator has no I/D state");
        }
    }
    RecoveredPidConfig p;p.algorithm=3;p.kpX=2;p.kpY=0;p.deadzoneX=p.deadzoneY=5;
    BallisticPid guarded;guarded.setConfig(p);
    auto pid=guarded.update({10,0},{},.01,false,false,nullptr,{.1,1});
    near(pid.afterDeadzone.x,2,"P limit does not move outside error into soft deadzone",1e-6);
    p.kpX=p.kpY=0;p.feedforwardX=p.feedforwardY=10;p.smoothMaxPixel=416;
    p.segmentEnabled=true;p.segment=10;p.motionPixelsPerCountX=.5;p.motionPixelsPerCountY=.6;
    guarded.reset();guarded.setConfig(p);pid=guarded.update({10,10},{100,-60},.01);
    near(pid.beforeRounding.x,2,"FF ceiling is one physical velocity handoff X",1e-5);
    near(pid.beforeRounding.y,-1,"FF ceiling is one physical velocity handoff Y",1e-5);
    guarded.resetAxes(true,true);pid=guarded.update({10,10},{100,-60},.01,true,true);
    check(pid.counts.x==0&&pid.counts.y==0&&pid.carry.norm()==0,"hard deadzones still suppress FF and carry");

    p={};p.algorithm=3;p.ballisticStrength=2.5;p.ballisticMaxTimeMs=1500;p.ballisticMaxOffsetPercent=100;
    for(int fps:{60,120,240,480})for(int direction:{-1,1}){
        BallisticLead lead;BallisticLead::Result r;int64_t stamp=1000000;
        const auto advance=[&](){stamp+=int64_t(std::llround(1e6/fps));return lead.update({200,152,8,16},{100./fps,direction*60./fps},416,320,p,1./fps,stamp,true);};
        for(int i=0;i<fps*3;++i)r=advance();
        near(r.applied,100,"diagonal forecast X",.05);near(r.appliedY,direction*60,"diagonal forecast Y",.05);
        p.maskX=true;r=advance();near(r.applied,0,"X masking independent");near(r.appliedY,direction*60,"Y remains while X masked",.05);
        p.maskX=false;p.maskY=true;r=advance();near(r.appliedY,0,"Y masking clears Y immediately");p.maskY=false;
        p.ballisticMaxOffsetPercent=10;for(int i=0;i<fps;++i)r=advance();
        near(r.limit,41.6,"X cap uses image width");near(r.limitY,32,"Y cap uses image height");
        check((r.flags&BallisticLead::OffsetLimit)&&(r.flags&BallisticLead::OffsetLimitY),"both cap flags visible");
        check(std::abs(r.applied)<=41.6&&std::abs(r.appliedY)<=32,"XY cap enforced after smoothing");
        p.ballisticStrength=0;r=advance();near(r.applied,0,"zero strength clears X");near(r.appliedY,0,"zero strength clears Y");
        p.ballisticStrength=2.5;p.ballisticMaxOffsetPercent=100;
    }

    ControllerConfig cfg;cfg.frameWidth=cfg.fovWidth=416;cfg.frameHeight=cfg.fovHeight=320;cfg.buckets.byClassId={Bucket::Aim};
    RecoveredAimController c,macro;c.setConfig(cfg,p);macro.setConfig(cfg,p);ControlOutput out;ControlInput in;
    for(int k=0;k<400;++k){in={};in.cross={208,160};in.dtSec=in.trackingDtSec=.005;in.nowUs=in.observationTimeUs=1000000+k*5000;
        in.frameIndex=in.captureSequence=k+1;in.candidates={{{204,152,8,16},0,.99}};
        in.motionEventSum={.5/p.motionPixelsPerCountX,-.3/p.motionPixelsPerCountY};out=c.update(in);
        in.macro.predictionMs=500;const auto other=macro.update(in);
        near(out.controlAnchor.x,other.controlAnchor.x,"macro X forecast replaced");near(out.controlAnchor.y,other.controlAnchor.y,"macro Y forecast replaced");
    }
    near(out.ballisticAppliedY,-60,"vertical forecast reaches full controller",.05);
    cfg.yWeakeningEnabled=true;c.setConfig(cfg,p);in.firing=true;in.nowUs+=5000;in.observationTimeUs+=5000;out=c.update(in);
    near(out.ballisticAppliedY,0,"firing Y weakening takes precedence over Y forecast");
    check(out.leadApplied>90,"Y weakening preserves X forecast");

    BallisticFollowCompensator follow;Vec2 offset;
    for(int k=0;k<600;++k)offset=follow.update({8,0},{416,320},{5,0},1000000+k*5000,.005);
    check(offset.x>10,"sustained bias is still learned");
    const auto before=offset.x;offset=follow.update({-8,0},{416,320},{5,0},4000000,.005);
    check(offset.x>before*.9,"opposite error does not erase learned follow at once");
    std::cout<<"PASS ballistic XY: independent caps/masks, macro deduplication, Y weakening, P guard deadzones, bounded FF and residual follow\n";
}
