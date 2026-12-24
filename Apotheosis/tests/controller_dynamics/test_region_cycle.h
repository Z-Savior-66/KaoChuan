#pragma once
#include "mouse/aim_path.h"
void regionCycleTests(){
    const Box box{100,100,100,200};AimPointConfig cfg;cfg.regionsEnabled=true;cfg.regions={{.25,.9,0,1},{.75,.2,0,1}};
    cfg.regionSwitchDelayMs=200;cfg.regionSwitchSpeedPercent=50;cfg.randomSeed=13;
    for(int fps:{30,60,120,240}){
        AimRegionCycle cycle;const double dt=1./fps;Vec2 previous{};uint64_t last=17;int switches=0;double low=1e9,high=-1e9;
        for(int frame=0;frame<fps*8;++frame){
            const auto sample=cycle.sample(17,cfg,frame?dt:0);const auto raw=computeAnchor(box.center(),box,cfg,sample);
            const auto out=cycle.update(raw,box,frame?dt:0);const Vec2 local{(out.point.x-box.x)/box.w,(out.point.y-box.y)/box.h};
            if(frame){check(std::abs(local.x-previous.x)<=.5*dt+1e-7&&std::abs(local.y-previous.y)<=.5*dt+1e-7,"region transition obeys peak speed instead of jumping");}
            if(frame<fps/5)check(sample==17,"region does not switch before dwell time");
            if(sample!=last){++switches;last=sample;}
            check(local.x>=0&&local.x<=1&&local.y>=0&&local.y<=1,"transition remains in target bounds");
            previous=local;low=std::min(low,out.point.y);high=std::max(high,out.point.y);
        }
        check(switches>1&&high-low>50,"weighted cycle revisits regions after travel and dwell");
        cycle.pause();const auto seed=cycle.sample(17,cfg,.2);const auto raw=computeAnchor(box.center(),box,cfg,seed);
        const auto paused=cycle.update(raw,box,.2).point;
        near((paused.x-box.x)/box.w,previous.x,1e-9,"paused cycle keeps local X");near((paused.y-box.y)/box.h,previous.y,1e-9,"paused cycle keeps local Y");
        const Box moved{200,150,200,400};const auto mapped=cycle.update(computeAnchor(moved.center(),moved,cfg,seed),moved,0).point;
        near((mapped.x-moved.x)/moved.w,previous.x,1e-9,"moving box has no transition lag");
    }
    cfg.regionSwitchDelayMs=0;AimRegionCycle disabled;
    for(int i=0;i<500;++i){const auto seed=disabled.sample(17,cfg,.01);const auto raw=computeAnchor(box.center(),box,cfg,seed);const auto out=disabled.update(raw,box,.01);
        check(seed==17&&!out.x&&!out.y&&(out.point-raw).norm()==0,"zero delay is exact legacy behavior");}
    std::cout<<"PASS region dwell, smooth speed, weighted switching, pause, box motion and disabled compatibility\n";
}
void regionCycleWithMotion(){
    ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=640;cfg.fovWidth=cfg.fovHeight=640;cfg.buckets.byClassId={Bucket::Aim};
    cfg.aimPoint=setup(3);cfg.aimPoint.regionsEnabled=true;cfg.aimPoint.regions={{.25,.8,.1,1},{.75,.3,.1,1}};
    cfg.aimPoint.regionSwitchDelayMs=200;cfg.aimPoint.regionSwitchSpeedPercent=50;
    RecoveredAimController ctl;ctl.setConfig(cfg,{});ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=1./120;in.candidates={{{200,200,100,200},0,.95}};
    Vec2 previous{};double low=1e9,high=-1e9;
    for(int i=0;i<3000;++i){in.frameIndex++;in.observationTimeUs+=8333;const auto out=ctl.update(in);check(out.hasTarget,"combined region/motion target remains tracked");
        if(i)check(std::abs(out.anchor.x-previous.x)<=50./120+1e-6&&std::abs(out.anchor.y-previous.y)<=100./120+1e-6,"within-region motion cannot jump at arrival after its hidden phase was paused");
        previous=out.anchor;low=std::min(low,previous.y);high=std::max(high,previous.y);
    }
    check(high-low>70,"combined movement visits both configured regions");
    std::cout<<"PASS timed region switching combined with random XY motion has no arrival discontinuity\n";
}
void horizontalCurveDeadzoneTests(){
    for(bool curved:{false,true}){
        ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=640;cfg.fovWidth=cfg.fovHeight=2048;cfg.buckets.byClassId={Bucket::Aim};
        RecoveredPidConfig pid;pid.kpX=pid.kpY=.2f;pid.kiX=pid.kiY=pid.kdX=pid.kdY=0;pid.deadzoneX=pid.deadzoneY=1;pid.hardDeadzoneY=40;
        RecoveredAimController ctl;ctl.setConfig(cfg,pid);boss::AimPathDriver path;boss::AimPathDriver::Params p;
        p.mode=boss::AimPathDriver::Mode::Bezier;p.cy1=p.cy2=.04;p.strength=1;path.configure(p);
        ControlInput in;in.cross={100,320};in.dtSec=.01;in.curveActive=curved;in.candidates={{{480,300,40,40},0,.95}};
        double peak=0;bool damping=false;
        for(int i=0;i<400;++i){in.frameIndex++;in.observationTimeUs+=10000;auto out=ctl.update(in);check(out.engaged,"horizontal target is tracked");
            boss::AimPathDriver::Result move{double(out.counts.x),double(out.counts.y)};
            if(curved)move=path.step(out.controlAnchor.x,out.controlAnchor.y,in.cross.x,in.cross.y,.01,out.targetId,move.move_x,move.move_y);
            if(out.counts.y<0)damping=true;
            if(!curved&&out.deadzoneHoldY)move.move_y=0;
            in.cross.x+=std::round(move.move_x)*.91;in.cross.y+=std::round(move.move_y)*.91;peak=std::max(peak,std::abs(in.cross.y-320));
        }
        if(curved){check(peak>2&&damping,"same-height pull draws an arc and keeps lateral PID return damping inside Y percent zone");check(std::hypot(in.cross.x-500,in.cross.y-320)<3,"curve converges back to target");}
        else near(peak,0,0,"curve-off retains Y free-wiggle deadzone exactly");
    }
    std::cout<<"PASS horizontal curve with large percent deadzone: visible arc, return damping, convergence and curve-off compatibility\n";
}

void deadzoneGeometryTests(){
    ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=640;cfg.fovWidth=cfg.fovHeight=640;cfg.buckets.byClassId={Bucket::Aim};
    RecoveredPidConfig pid;pid.deadzoneX=10;pid.deadzoneY=20;pid.hardDeadzoneX=25;pid.hardDeadzoneY=10;
    RecoveredAimController ctl;ctl.setConfig(cfg,pid);ControlInput in;in.cross={319,319};in.pendingMotionPx={3,4};in.dtSec=.01;in.candidates={{{280,280,80,80},0,.9}};
    auto out=ctl.update(in);check(out.deadzoneHoldX&&out.deadzoneHoldY,"test enters percent zone");
    near(out.deadzones.softCenter.x,317,1e-9,"soft preview center includes pending Smith displacement");near(out.deadzones.softCenter.y,316,1e-9,"soft preview Y matches PID error coordinates");
    near(out.deadzones.softRadius.x,10,0,"soft preview uses active-bank X radius");near(out.deadzones.softRadius.y,20,0,"soft preview uses active-bank Y radius");
    near(out.deadzones.percentBounds.x,300,1e-9,"percent zone uses current box width");near(out.deadzones.percentBounds.y,312,1e-5,"percent zone uses current box height");
    out=ctl.update(in);near(out.deadzones.percentBounds.x,298,1e-9,"preview includes actual held-axis release margin");
    cfg.aimPoint.xOffset=cfg.aimPoint.xOffsetMax=0;ctl.setConfig(cfg,pid);out=ctl.update(in);
    near(out.deadzones.percentBounds.x,280,1e-9,"percent preview remains clipped at left box edge");
    in.autoFire=true;out=ctl.update(in);near(out.deadzones.softRadius.norm(),0,0,"bypassed pixel deadzone is not displayed as active");
    std::cout<<"PASS deadzone preview geometry: active radii, Smith center, percentage sizing, hysteresis, clipping and bypass\n";
}
