#include "control/recovered_aim_controller.h"
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <limits>
#include <vector>
using namespace control;
void check(bool ok,const char* why){if(!ok){std::cerr<<"FAIL: "<<why<<'\n';std::exit(1);}}
void near(double a,double b,double eps,const char* why){check(std::abs(a-b)<=eps,why);}
Vec2 basePoint(Vec2 center,const Box& box,AimPointConfig c,uint64_t seed,Vec2 cross={}){
    if(c.motionMode&1)c.nearestY=false;
    return computeAnchor(center,box,c,seed,&cross);
}
AimPointConfig setup(int mode){AimPointConfig c;c.xOffset=.25;c.xOffsetMax=.75;c.yOffset=.2;c.yOffsetMax=.8;c.motionMode=mode;c.motionSpeedPercent=25;c.randomSeed=13;return c;}
void rectanglePaths(){
    const Box box{100,100,80,120};const auto center=box.center();
    for(int mode:{1,2,3}){
        std::vector<Vec2> reference;
        for(int fps:{30,60,120,240}){
            auto c=setup(mode);AimPointMotion motion;const auto base=basePoint(center,box,c,42);
            auto result=motion.update(base,center,box,c,42,0);Vec2 previous=result.point;
            double minX=previous.x,maxX=previous.x,minY=previous.y,maxY=previous.y;
            for(int frame=1;frame<=fps*20;++frame){
                result=motion.update(base,center,box,c,42,1./fps);
                const auto p=result.point;
                check(p.x>=120-1e-8&&p.x<=160+1e-8&&p.y>=124-1e-8&&p.y<=196+1e-8,"all random legs remain in the configured X/Y intervals");
                if(!(mode&2))near(p.x,base.x,1e-12,"Y-only movement preserves X");
                if(!(mode&1))near(p.y,base.y,1e-12,"X-only movement preserves Y");
                check(std::abs(p.x-previous.x)<=40*.25/fps+1e-7&&std::abs(p.y-previous.y)<=72*.25/fps+1e-7,"smooth interpolation respects the configured peak speed");
                if(frame%(fps/2)==0){const auto index=size_t(frame/(fps/2)-1);
                    if(fps==30)reference.push_back(p);else check((p-reference[index]).norm()<1e-7,"same elapsed time produces the same trajectory across FPS");}
                minX=std::min(minX,p.x);maxX=std::max(maxX,p.x);minY=std::min(minY,p.y);maxY=std::max(maxY,p.y);previous=p;
            }
            if(mode&2)check(maxX-minX>15,"X explores the interval instead of sticking to an edge");
            if(mode&1)check(maxY-minY>25,"Y explores the interval instead of sticking to an edge");
            motion.pause();near((motion.update(base,center,box,c,42,.2).point-previous).norm(),0,1e-8,"reacquisition freezes the phase instead of catching up through lost frames");
            const Box resized{200,80,160,240};const auto newBase=basePoint(resized.center(),resized,c,42);
            const auto scaled=motion.update(newBase,resized.center(),resized,c,42,0).point;
            near((scaled.x-200)/160,(previous.x-100)/80,1e-8,"box motion/resizing preserves local X fraction");
            near((scaled.y-80)/240,(previous.y-100)/120,1e-8,"box motion/resizing preserves local Y fraction");
        }
    }
    std::cout<<"PASS Y/X/XY bounds, exploration, peak speed, 30/60/120/240 FPS, pause and box-local geometry\n";
}
void regionPaths(){
    const Box box{100,100,80,120};const auto center=box.center();
    for(int mode:{1,2,3})for(uint64_t sample:{1,13,42,91}){
        auto c=setup(mode);c.regionsEnabled=true;c.regions={{.25,.8,.12,3},{.75,.3,.1,1}};c.nearestY=true;
        const auto base=basePoint(center,box,c,sample,center);const AimRegion* chosen=nullptr;
        for(const auto& region:c.regions){const Vec2 rc{center.x+(region.x-.5)*box.w,center.y+(.5-region.y)*box.h};if((base-rc).norm()<=region.radius*80+1e-7)chosen=&region;}
        check(chosen!=nullptr,"initial point selects one weighted region");
        const Vec2 rc{center.x+(chosen->x-.5)*box.w,center.y+(.5-chosen->y)*box.h};AimPointMotion motion;
        for(int i=0;i<2400;++i){const auto p=motion.update(base,center,box,c,sample,1./120).point;
            check((p-rc).norm()<=chosen->radius*80+1e-7,"moving points never switch or escape the chosen circular region");}
    }
    {
        auto c=setup(3);c.regionsEnabled=true;c.regions={{.05,.95,.3,1}};
        const auto base=basePoint(center,box,c,42);AimPointMotion motion;int boundary=0;
        const Vec2 rc{104,106};
        for(int i=0;i<2400;++i){const auto p=motion.update(base,center,box,c,42,1./120).point;
            check(p.x>=100&&p.y>=100&&(p-rc).norm()<=24+1e-7,"edge regions stay inside both the target box and the circle");
            boundary+=p.x<100+1e-7||p.y<100+1e-7;
        }
        check(boundary<40,"clipped circular regions must not accumulate random legs on the box edge");
    }
    auto c=setup(3);c.xOffset=c.xOffsetMax=.5;c.yOffset=c.yOffsetMax=.7;AimPointMotion motion;
    const auto base=basePoint(center,box,c,42);const auto p=motion.update(base,center,box,c,42,.01);
    check(!p.x&&!p.y&&p.point.x==base.x&&p.point.y==base.y,"zero-width intervals are fixed and do not bypass deadzones");
    c.motionMode=0;const auto unchanged=motion.update(base,center,box,c,42,.1);check(unchanged.point.x==base.x&&unchanged.point.y==base.y,"off mode preserves original sampling exactly");
    check(cleanAimMotionMode(99)==0&&cleanAimMotionMode(-1)==0&&cleanAimMotionSpeed(std::numeric_limits<double>::quiet_NaN())==25&&cleanAimMotionSpeed(999)==200,"malformed settings cannot enable random motion or produce invalid timing");
    std::cout<<"PASS weighted-region containment, fixed intervals, off mode and malformed settings\n";
}
void controllerMotion(){
    ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=640;cfg.fovWidth=cfg.fovHeight=600;cfg.buckets.byClassId={Bucket::Aim,Bucket::Aim};cfg.aimPoint=setup(1);cfg.aimPoint.nearestY=true;
    RecoveredPidConfig pid;pid.hardDeadzoneX=pid.hardDeadzoneY=100;pid.kdY=.1f;
    RecoveredAimController ctl;ctl.setConfig(cfg,pid);ControlInput in;in.cross={140,110};in.dtSec=in.trackingDtSec=.01;
    in.candidates={{{100,100,80,120},0,.95}};
    auto tick=[&]{in.observationTimeUs+=10000;in.nowUs=in.observationTimeUs;in.frameIndex++;return ctl.update(in);};
    double minY=1e9,maxY=-1e9;bool moved=false;ControlOutput last;
    for(int i=0;i<1600;++i){last=tick();check(last.hasTarget,"controller holds the measured target");
        check(!last.deadzoneHoldY&&last.deadzoneHoldX,"only the moving axis bypasses the hard deadzone");
        check(last.anchor.y>=124&&last.anchor.y<=196,"nearest-Y cannot overwrite the moving point");
        check(std::isfinite(last.derivativeRaw.y),"moving reference remains valid with the restored error-based derivative");
        minY=std::min(minY,last.anchor.y);maxY=std::max(maxY,last.anchor.y);moved|=last.counts.y!=0;
    }
    check(maxY-minY>25&&moved,"controller produces movement despite nearest-Y and large hard deadzone");
    const auto before=last.anchor;in.candidates.clear();for(int i=0;i<2;++i)check(!tick().engaged,"lost detections cannot produce random mouse movement");
    in.candidates={{{100,100,80,120},0,.95}};last=tick();near(last.anchor.y,before.y,1e-6,"brief loss preserves the same random phase on reacquisition");
    cfg.aimPoint.motionMode=3;ctl.setConfig(cfg,pid);in.macro.partY=.25;
    for(int i=0;i<50;++i)near(tick().anchor.y,130,1e-9,"macro-specified Y remains exact while X motion is active");
    in.macro.partY=-1;cfg.aimPoint.motionMode=0;ctl.setConfig(cfg,pid);last=tick();near(last.anchor.y,124,1e-9,"turning motion off restores nearest-Y boundary behavior");
    std::cout<<"PASS integrated controller output, nearest-Y precedence, deadzones, original D, brief loss, macro priority and off restoration\n";
}
void movingClosedLoop(){
    double worstRms=0;int scenarios=0;
    // Restored PID gains are per-frame. Cross-FPS random trajectory consistency
    // is checked above; exercise integrated output at the original tuning.
    for(int mode:{1,2,3})for(int fps:{120})for(int lagMs:{0,33})for(double gain:{.91}){
        ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=640;cfg.fovWidth=cfg.fovHeight=640;
        cfg.buckets.byClassId={Bucket::Aim};cfg.aimPoint=setup(mode);cfg.aimPoint.nearestY=true;
        RecoveredPidConfig pid;pid.motionPixelsPerCountX=pid.motionPixelsPerCountY=float(gain);pid.motionDelayMs=float(lagMs);
        pid.kdX=pid.kdY=.01f;
        pid.hardDeadzoneX=pid.hardDeadzoneY=100;
        RecoveredAimController ctl;ctl.setConfig(cfg,pid);
        struct Move{double due;Counts counts;};std::deque<Move> queue;
        Vec2 camera{};double energy=0;int samples=0;const double dt=1./fps;
        for(int frame=0;frame<8*fps;++frame){
            const double t=frame*dt;Counts applied{};
            while(!queue.empty()&&queue.front().due<=t+1e-9){applied.x+=queue.front().counts.x;applied.y+=queue.front().counts.y;queue.pop_front();}
            camera+=Vec2{double(applied.x),double(applied.y)}*gain;
            if(t>2&&t<3)camera.y-=10*dt; // External recoil, independent of successful mouse sends.
            Vec2 pending{};for(const auto& move:queue)pending+=Vec2{double(move.counts.x),double(move.counts.y)}*gain;
            ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=dt;in.frameIndex=frame+1;
            in.observationTimeUs=1000000+int64_t(std::llround(t*1e6));in.nowUs=in.observationTimeUs;
            in.motionEventSum={double(applied.x),double(applied.y)};in.pendingMotionPx=pending;
            const bool missing=t>4.05&&t<4.069;in.detectionFresh=!missing;
            if(!missing)in.candidates={{{310-camera.x,240-camera.y,80,120},0,.95}};
            const auto out=ctl.update(in);check(out.engaged!=missing,"moving closed loop pauses only on a missed observation");
            if(out.counts.x||out.counts.y)queue.push_back({t+lagMs*.001,out.counts});
            if(!missing&&t>1){
                const auto error=out.controlAnchor-in.cross-pending;
                if(mode&2){check(std::abs(error.x)<40,"X movement cannot diverge under delay");energy+=error.x*error.x;++samples;}
                if(mode&1){check(std::abs(error.y)<40,"Y movement cannot diverge under recoil and delay");energy+=error.y*error.y;++samples;}
            }
        }
        const double rms=std::sqrt(energy/samples);
        if(rms>=4)std::cerr<<"motion loop mode="<<mode<<" fps="<<fps<<" delay="<<lagMs<<" gain="<<gain<<" rms="<<rms<<'\n';
        check(rms<4,"controller tracks the moving point through recoil, send delay and a brief miss");
        worstRms=std::max(worstRms,rms);++scenarios;
    }
    std::cout<<"PASS "<<scenarios<<" moving-point closed loops: Y/X/XY, FPS, gain, delay, recoil and brief loss; worst RMS="<<worstRms<<" px\n";
}

#include "test_region_cycle.h"
int main(){deadzoneGeometryTests();regionCycleTests();regionCycleWithMotion();horizontalCurveDeadzoneTests();rectanglePaths();regionPaths();controllerMotion();movingClosedLoop();}
