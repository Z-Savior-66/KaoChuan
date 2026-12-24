#include "control/recovered_aim_controller.h"
#ifndef LEGACY_CROSSHAIR_SMITH
#include "control/crosshair_relative_motion.h"
#endif
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
using namespace control;
namespace {
constexpr double pi=3.141592653589793;
void check(bool ok,const char* message){if(!ok){std::cerr<<"FAIL "<<message<<'\n';std::exit(1);}}
void near(double a,double b,double eps,const char* message){
    if(std::abs(a-b)>eps)std::cerr<<"actual="<<a<<" expected="<<b<<" tolerance="<<eps<<'\n';
    check(std::abs(a-b)<=eps,message);
}
ControllerConfig settings(bool optical=true){
    ControllerConfig c;c.frameWidth=c.frameHeight=640;c.fovWidth=c.fovHeight=640;
    c.buckets.byClassId={Bucket::Aim};c.requireFreshCrosshair=false;
#ifndef LEGACY_CROSSHAIR_SMITH
    c.relativeCrosshairMotion=optical;
#else
    (void)optical;
#endif
    return c;
}
RecoveredPidConfig tuning(){
    RecoveredPidConfig p;p.kpX=p.kpY=.7f;p.kiX=p.kiY=0;p.kdX=p.kdY=.01f;
    p.deadzoneX=p.deadzoneY=0;p.feedforwardX=p.feedforwardY=.025f;
    p.motionDelayMs=14;p.smoothMaxPixel=50;return p;
}
ControlInput observation(int frame,int fps,Vec2 center,Vec2 cross){
    ControlInput in;in.dtSec=in.trackingDtSec=1./fps;in.frameIndex=in.captureSequence=frame+1;
    in.observationTimeUs=1000000+int64_t(std::llround(frame*1e6/fps));in.nowUs=in.observationTimeUs;
    in.cross=cross;in.crosshairFresh=true;in.candidates={{{center.x-20,center.y-20,40,40},0,.95}};
#ifndef LEGACY_CROSSHAIR_SMITH
    in.crosshairReference=CrosshairReference::Observed;
#endif
    return in;
}
#ifndef LEGACY_CROSSHAIR_SMITH
void commonMotion(){
    for(int fps:{60,120,240,480})for(double gain:{.4,.91,2.}){
        RecoveredAimController ctl;auto p=tuning();p.kpX=p.kpY=p.kdX=p.kdY=0;
        p.motionPixelsPerCountX=p.motionPixelsPerCountY=float(gain);ctl.setConfig(settings(),p);
        for(int frame=0;frame<2*fps;++frame){
            const Vec2 bob{12*std::sin(frame*2*pi/fps),24*std::sin(frame*2*pi/fps)};
            auto in=observation(frame,fps,Vec2{320,320}+bob,Vec2{320,320}+bob);
            in.pendingMotionPx={8,10};const auto out=ctl.update(in);
            check(out.hasTarget,"common motion keeps target association");
            near(out.controlVelocity.norm(),0,1e-8,"common motion is removed before velocity filtering");
            near(out.smithLead.norm(),0,1e-8,"common motion cannot create Smith lead");
            check(out.counts.x==0&&out.counts.y==0,"common motion cannot create FF sends");
            near(out.pendingMotionPx.y,10,0,"Smith remains active during color search");
        }
    }
    std::cout<<"PASS common optical/target motion: 4 FPS x 3 gains, retained Smith pending\n";
}
void observerParity(){
    RecoveredTracker tracker;RecoveredTrackerConfig c;c.frameMinDimension=640;tracker.setConfig(c);
    CrosshairRelativeMotion relative;
    int64_t previousUs=0;
    for(int frame=0;frame<400;++frame){
        const Vec2 center{320+16*std::sin(frame*.012),320+12*std::cos(frame*.017)};
        auto in=observation(frame,240,center,{320,320});
        if(previousUs)in.trackingDtSec=(in.observationTimeUs-previousUs)*1e-6;
        previousUs=in.observationTimeUs;
        in.motionEventSum={double(frame%3-1),double(frame%5-2)};
        const auto target=tracker.update(in.candidates,in.trackingDtSec,in.motionEventSum).front();
        const auto result=relative.update(true,target,in,c);
        near(result.velocity.x,target.velocity.x,1e-8,"same motion filter X with stationary optical point");
        near(result.velocity.y,target.velocity.y,1e-8,"same motion filter Y with stationary optical point");
        near(result.predictVelocity.x,target.predictVelocity.x,1e-8,"same prediction with stationary optical point");
    }
    const auto same=relative.update(true,tracker.update({{{300,300,40,40},0,.95}},1./240).front(),
        observation(399,240,{320,320},{320,320}),c);
    check(!same.observationReseeded,"duplicate observations cannot reseed motion");
    std::cout<<"PASS original motion filter parity, gain feedback and duplicate image handling\n";
}
void successfulSendAccounting(){
    CrosshairRelativeMotion relative;RecoveredTrackerConfig c;c.frameMinDimension=640;
    RecoveredTracker tracker;tracker.setConfig(c);
    RecoveredTrack target;target.id=1;target.classId=0;target.confidence=.95;
    Vec2 camera{};
    for(int frame=0;frame<300;++frame){
        const Vec2 applied=frame==0?Vec2{}:Vec2{double(frame%3-1),double(frame%5-2)};
        camera+=Vec2{applied.x*c.motionPixelsPerCount.x,applied.y*c.motionPixelsPerCount.y};
        const Vec2 bob{8*std::sin(frame*.02),20*std::sin(frame*.025)};
        auto in=observation(frame,240,Vec2{320,320}+bob-camera,Vec2{320,320}+bob);
        in.motionEventSum=applied;
        target=tracker.update(in.candidates,in.trackingDtSec,in.motionEventSum).front();
        const auto out=relative.update(true,target,in,c);
        near(out.velocity.norm(),0,1e-8,"successful sends compensate relative motion exactly once");
        near(out.predictVelocity.norm(),0,1e-8,"self-motion cannot become relative target prediction");
    }
    std::cout<<"PASS successful mouse sends remain the only Smith/self-motion input\n";
}
void transitions(){
    RecoveredAimController ctl;auto p=tuning();p.feedforwardX=p.feedforwardY=0;ctl.setConfig(settings(),p);
    for(int frame=0;frame<20;++frame)ctl.update(observation(frame,240,{340,340},{330,330}));
    auto in=observation(20,240,{340,340},{320,320});in.crosshairFresh=false;
    in.crosshairReference=CrosshairReference::Center;in.pendingMotionPx={3,4};
    auto out=ctl.update(in);near(out.derivativeRaw.norm(),0,0,"center fallback does not manufacture D acceleration");
    check(out.counts.x!=0||out.counts.y!=0,"P remains immediate on reference change");
    in=observation(21,240,{340,340},{330,330});out=ctl.update(in);
    near(out.derivativeRaw.norm(),0,0,"fresh color resumes without differentiating an origin jump");
    in=observation(22,240,{340,340},{330,331});out=ctl.update(in);
    check(std::abs(out.derivativeRaw.y)>0,"real optical movement still reaches D");
    in=observation(23,240,{340,340},{330,331});in.crosshairFresh=false;
    in.crosshairReference=CrosshairReference::Held;ctl.update(in);
    in=observation(24,240,{340,340},{330,350});out=ctl.update(in);
    near(out.derivativeRaw.norm(),0,0,"held-to-fresh coordinates do not create a one-frame D burst");
    check(std::isfinite(out.controlVelocity.y)&&out.controlVelocity.y<0,
        "fresh optical motion uses the complete held interval");
    std::cout<<"PASS center/held/fresh transitions, immediate P and real D response\n";
}
void opticalDirection(){
    RecoveredAimController ctl;auto p=tuning();p.kpX=p.kpY=p.kdX=p.kdY=0;
    ctl.setConfig(settings(),p);ControlOutput out;
    for(int frame=0;frame<80;++frame)out=ctl.update(observation(frame,240,{320,320},{320,320+frame*.2}));
    check(out.controlVelocity.y < -20 && out.counts.y <= 0,"isolated reticle motion gets the opposite relative FF");
    near(out.trackedVelocity.y,0,0,"reticle estimation never modifies target tracker velocity");
    auto in=observation(80,240,{320,320},{320,336});in.crosshairFresh=false;
    in.crosshairReference=CrosshairReference::Held;ctl.update(in);
    in=observation(81,240,{320,320},{320,350});out=ctl.update(in);
    check(out.controlVelocity.y<0&&out.controlVelocity.y>-2000,
        "recovery measures reticle travel over the full observation interval");
    std::cout<<"PASS optical-only movement, unchanged target tracker and loss/recovery\n";
}
void cachedObservationIntervals(){
    for(int every:{2,3,6}){
        CrosshairRelativeMotion relative;RecoveredTrackerConfig c;c.frameMinDimension=640;
        RecoveredTrack target;target.id=1;target.classId=0;target.confidence=.95;
        target.velocity=target.predictVelocity={0,24};
        Vec2 camera{},lastCross{320,320};
        for(int frame=0;frame<500;++frame){
            const Vec2 applied=frame==0?Vec2{}:Vec2{double(frame%3-1),double(frame%5-2)};
            camera+=applied*.91;const Vec2 realCross{320,320+frame*.1};
            const bool fresh=frame%every==0;if(fresh)lastCross=realCross;
            auto in=observation(frame,240,realCross-camera,lastCross);
            in.motionEventSum=applied;in.crosshairFresh=fresh;
            in.crosshairReference=fresh?CrosshairReference::Observed:CrosshairReference::Held;
            target.observedBox=in.candidates.front().box;
            const auto out=relative.update(true,target,in,c);
            if(frame>300){
                // Integer microsecond image stamps quantize the 24 px/s ramp.
                near(out.velocity.norm(),0,.01,"frequency-mode caching retains relative velocity without FF handoff");
                near(out.predictVelocity.norm(),0,.01,"all held-frame sends are matched once to next color observation");
            }
            const auto duplicate=relative.update(true,target,in,c);
            near(duplicate.velocity.y,out.velocity.y,1e-8,"duplicate cached frames cannot replay successful sends");
        }
    }
    for(int every:{1,2,3,6}){
        CrosshairRelativeMotion relative;RecoveredTracker tracker;RecoveredTrackerConfig c;c.frameMinDimension=640;
        tracker.setConfig(c);
        for(int frame=0;frame<600;++frame){
            const Vec2 center{320+15*std::sin(frame*.025),320+12*std::cos(frame*.03)};
            auto in=observation(frame,240,center,{320,320});
            const auto target=tracker.update(in.candidates,in.trackingDtSec).front();
            in.crosshairFresh=frame%every==0;
            in.crosshairReference=in.crosshairFresh?CrosshairReference::Observed:CrosshairReference::Held;
            const auto out=relative.update(true,target,in,c);
            near(out.velocity.x,target.velocity.x,1e-8,"cached color cannot slow original X target FF");
            near(out.velocity.y,target.velocity.y,1e-8,"cached color cannot slow original Y target FF");
            near(out.predictVelocity.x,target.predictVelocity.x,1e-8,"cached color preserves original start/stop/reversal prediction");
        }
    }
    std::cout<<"PASS 1/2, 1/3 and 1/6 optical frequency, held-frame send accumulation and duplicate suppression\n";
}
void stationaryReticleControllerParity(){
    for(int every:{1,2,3,6}){
        RecoveredAimController optical,fixed;auto p=tuning();p.followX=p.followY=2;p.leadHalfBox=.5f;
        optical.setConfig(settings(true),p);fixed.setConfig(settings(false),p);
        for(int frame=0;frame<600;++frame){
            auto in=observation(frame,240,{320+15*std::sin(frame*.025),320+12*std::cos(frame*.03)},{320,320});
            in.crosshairFresh=frame%every==0;in.macro.predictionMs=15;
            in.crosshairReference=in.crosshairFresh?CrosshairReference::Observed:CrosshairReference::Held;
            const auto a=optical.update(in),b=fixed.update(in);
            check(a.counts.x==b.counts.x&&a.counts.y==b.counts.y,
                "stationary optical reticle preserves full-rate target output including cached images");
            near(a.derivativeRaw.x,b.derivativeRaw.x,1e-7,"stationary cached reticle preserves original D");
            near(a.controlAnchor.x,b.controlAnchor.x,1e-7,"stationary cached reticle preserves lead/follow/start/stop response");
        }
    }
    std::cout<<"PASS full controller parity with stationary optical point: cached/full rate, D, FF, Smith, lead and follow\n";
}
#endif
struct Metrics{double rms=0,peak=0,jerk=0;long long sumX=0,sumY=0;};
Metrics loop(int fps,int lagMs,int scenario,bool optical,float kd){
    auto cfg=settings(optical);auto p=tuning();p.motionDelayMs=float(lagMs);p.kdX=p.kdY=kd;
    RecoveredAimController ctl;ctl.setConfig(cfg,p);
    struct Send{double due;Counts counts;};std::deque<Send> queue;Vec2 camera{};
    Metrics m;int samples=0;Counts previous{};
    for(int frame=0;frame<6*fps;++frame){
        const double t=double(frame)/fps;Counts applied{};
        while(!queue.empty()&&queue.front().due<=t+1e-9){
            applied.x+=queue.front().counts.x;applied.y+=queue.front().counts.y;queue.pop_front();
        }
        camera+=Vec2{double(applied.x)*p.motionPixelsPerCountX,double(applied.y)*p.motionPixelsPerCountY};
        const double bob=t<1?0:24*std::sin((t-1)*2*pi*2);
        const double targetBob=scenario==0?bob:scenario==1?0:scenario==2?.6*bob:0;
        const double crossBob=scenario==3?0:bob;
        const double move=scenario==3?(t<1?0:t<2?(t-1)*40:t<3?40:t<4?40-(t-3)*80:-40):0;
        const Vec2 target{320+move-camera.x,320+targetBob-camera.y};
        auto in=observation(frame,fps,target,{320,320+crossBob});
        in.motionEventSum={double(applied.x),double(applied.y)};
        for(const auto& send:queue)in.pendingMotionPx+=Vec2{double(send.counts.x)*p.motionPixelsPerCountX,double(send.counts.y)*p.motionPixelsPerCountY};
        const auto out=ctl.update(in);check(out.hasTarget,"closed-loop target remains associated");
        if(out.counts.x||out.counts.y)queue.push_back({t+lagMs*.001,out.counts});
        if(t>=1){
            const auto e=target-in.cross;m.rms+=e.normSq();m.peak=std::max(m.peak,e.norm());
            m.jerk=std::max(m.jerk,std::hypot(double(out.counts.x-previous.x),double(out.counts.y-previous.y)));
            m.sumX+=out.counts.x;m.sumY+=out.counts.y;++samples;
        }
        previous=out.counts;
    }
    m.rms=std::sqrt(m.rms/samples);return m;
}
void matrix(const char* path){
    std::ofstream csv(path);csv<<"scenario,fps,lag_ms,optical,kd,rms_px,peak_px,peak_count_step,sum_x,sum_y\n"<<std::setprecision(12);
    for(int scenario:{0,1,2,3})for(int fps:{120,240,480})for(int lag:{0,4,14,30})
        for(bool optical:{false,true})for(float kd:{0.f,.01f,.12f}){
            const auto m=loop(fps,lag,scenario,optical,kd);
#ifndef LEGACY_CROSSHAIR_SMITH
            if(optical&&scenario==0)
                near(m.rms,0,1e-8,"subpixel common motion cannot create a high-D/Smith limit cycle");
#endif
            csv<<scenario<<','<<fps<<','<<lag<<','<<optical<<','<<kd<<','<<m.rms<<','<<m.peak<<','<<m.jerk<<','<<m.sumX<<','<<m.sumY<<'\n';
            check(std::isfinite(m.rms)&&m.peak<100,"optical/Smith loop remains bounded");
        }
    std::cout<<"PASS 288 delayed closed loops (common/optical/mixed bob, start-stop-reversal, fixed/color, default/low/zero D, 120/240/480 FPS)\n";
}
}
int main(int argc,char** argv){
#ifndef LEGACY_CROSSHAIR_SMITH
    commonMotion();observerParity();successfulSendAccounting();transitions();opticalDirection();cachedObservationIntervals();stationaryReticleControllerParity();
#endif
    matrix(argc>1?argv[1]:"crosshair-smith.csv");
}
