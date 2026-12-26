#include "control/recovered_aim_controller.h"
#include "mouse/aim_path.h"
#include "runtime/aimpoint_recoil.h"
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <set>
using namespace control;
void check(bool ok,const char* why){if(!ok){std::cerr<<"FAIL: "<<why<<'\n';std::exit(1);}}
void near(double a,double b,const char* why){check(std::abs(a-b)<1e-6,why);}

void smoothFov(){
    for(int fps:{30,60,120,240}){
        DynamicFov fov;fov.configure({240,180},true,40,1000,1000);double previous=120;
        for(int frame=0;frame<fps;++frame){fov.follow({}, {},1./fps);const double radius=fov.radii().x;
            check(radius<=previous&&radius>=20,"FOV shrinks monotonically without dropping below its target");
            check(previous-radius<=151./fps,"per-frame shrink stays within the smooth animation speed bound");previous=radius;}
        near(fov.radii().x,20,"same shrink duration completes at every FPS");
        for(int frame=0;frame<fps;++frame){fov.release(1./fps);check(fov.radii().x>=previous,"FOV expands monotonically");previous=fov.radii().x;}
        near(fov.radii().x,120,"same expansion duration completes at every FPS");
    }
}

void randomCurves(){
    boss::AimPathDriver path;boss::AimPathDriver::Params p;p.mode=boss::AimPathDriver::Mode::Random;
    p.strength=1;p.random_amplitude=.2;p.pixels_per_count_x=p.pixels_per_count_y=1;
    std::set<int> signatures;
    for(int acquisition=0;acquisition<12;++acquisition){
        path.reset();double sum=0;
        for(int frame=0;frame<20;++frame){path.configure(p);const auto move=path.step(400,0,frame*20.,0,.01,7,20,0);
            check(std::isfinite(move.move_x)&&std::isfinite(move.move_y),"random curve stays finite");
            check(std::hypot(move.move_x,move.move_y)<=20+1e-7,"random curve cannot amplify the controller's step");sum+=move.move_y;}
        signatures.insert(int(std::round(sum*10000)));
        const auto settled=path.step(400,0,400,0,.01,7,.25,-.3);
        near(settled.move_x,.25,"settled random curve preserves final X correction");near(settled.move_y,-.3,"settled random curve preserves final Y correction");
    }
    check(signatures.size()>=8,"repeated acquisitions of the same target get different curves");
    p.strength=0;path.configure(p);const auto linear=path.step(400,0,0,0,.01,7,5,.1);
    near(linear.move_x,5,"zero random influence is exact X passthrough");near(linear.move_y,.1,"zero random influence is exact Y passthrough");
}

void recoilTransfer(){
    ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=640;cfg.fovWidth=cfg.fovHeight=640;
    cfg.buckets.byClassId={Bucket::Aim,Bucket::Aim};RecoveredAimController ctl;ctl.setConfig(cfg,{});
    ControlInput in;in.dtSec=in.trackingDtSec=.02;in.cross={320,260};in.candidates={{{300,220,40,80},0,.9}};
    in.aimpointRecoilResetOnTarget=true;runtime::AimpointRecoilGate ramp;int64_t now=1000;
    auto tick=[&]{now+=20;in.frameIndex++;in.observationTimeUs=now*1000;in.nowUs=in.observationTimeUs;
        in.aimpointRecoilYpx=ramp.update(true,true,now,100,80);auto out=ctl.update(in);if(out.resetAimpointRecoil)ramp.reset();return out;};
    ControlOutput out;for(int i=0;i<20;++i)out=tick();
    check(out.hasTarget&&out.anchor.y>280,"first target accumulates recoil while firing");
    const int original=out.targetId;in.candidates={{{480,100,40,80},1,.9}};
    int transferred=0;
    for(int i=0;i<8;++i){out=tick();if(!out.hasTarget)continue;++transferred;check(out.targetId!=original,"sweep selects a different target");
        near(out.anchor.y,140,"new target does not inherit the old downward offset");check(out.resetAimpointRecoil,"recoil clock stays reset while crosshair travels to the new box");}
    check(transferred>=4,"ordinary target-loss confirmation eventually transfers to the new target");
    in.cross={500,140};out=tick();near(out.anchor.y,140,"arrival frame begins at the unshifted Y point");
    for(int i=0;i<8;++i)out=tick();check(out.anchor.y>145,"recoil resumes after entering the new target box");
    in.aimpointRecoilResetOnTarget=false;in.candidates={{{300,220,40,80},0,.9}};
    for(int i=0;i<4;++i){out=tick();if(out.hasTarget)break;}
    check(out.anchor.y>265&&!out.resetAimpointRecoil,"disabled switch keeps the existing held-fire accumulation");
}

void distancePoints(){
    WorldSettings settings;settings.enabled=settings.distanceAimEnabled=true;settings.distanceAimThresholdM=20;
    settings.nearAimY={.8,.7,.6};settings.farAimY={.3,.2,.1};WorldTarget entity;
    entity.observed=true;entity.rangeState=0;entity.rangeUs=1000000;entity.rangeMeters=20;
    near(*distanceAimY(settings,0,entity,1000000),.8,"20 m belongs to the near Y segment");
    entity.rangeMeters=20.01;near(*distanceAimY(settings,2,entity,1000000),.1,"over 20 m uses the scoped far Y");
    check(!distanceAimY(settings,0,entity,1000001),"old range measurements cannot select a new frame's Y");
    entity.rangeMeters=-1;check(!distanceAimY(settings,0,entity,1000000),"unknown distance falls back to the original Y");
    for(int bank=0;bank<3;++bank)for(double range:{20.,21.}){
        ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=640;cfg.fovWidth=cfg.fovHeight=640;
        cfg.world=settings;cfg.worldBank=bank;cfg.worldContext="distance-test";cfg.buckets.byClassId={Bucket::Aim};
        RecoveredAimController ctl;ctl.setConfig(cfg,{});ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=.01;
        in.observationTimeUs=in.nowUs=1000000;in.captureSequence=1;in.frameIndex=1;
        const Box box{300,200,40,200};in.candidates={{box,0,.95}};
        auto world=std::make_shared<WorldView>();world->context=cfg.worldContext;world->bank=bank;world->sequence=1;world->capturedUs=1000000;
        entity={};entity.id=42;entity.classId=0;entity.box=box;entity.confidence=.95;entity.observed=true;
        entity.rangeState=0;entity.rangeUs=1000000;entity.rangeMeters=range;entity.parts={{0,box}};world->targets={entity};in.worldObservation=world;
        const auto out=ctl.update(in);check(out.hasTarget,"controller acquires the entity for distance Y selection");
        const double y=range<=20?settings.nearAimY[bank]:settings.farAimY[bank];
        check(std::abs(out.anchor.y-(400-y*200))<=1,"actual controller applies near/far Y independently for all three banks");
        in.macro.partY=.2;const auto macro=ctl.update(in);near(macro.anchor.y,240,"explicit macro part Y retains priority over distance segments");
    }
}
int main(){smoothFov();randomCurves();recoilTransfer();distancePoints();std::cout<<"PASS smooth FOV at 30/60/120/240 FPS, random curves, recoil target reset and distance Y integration\n";}
