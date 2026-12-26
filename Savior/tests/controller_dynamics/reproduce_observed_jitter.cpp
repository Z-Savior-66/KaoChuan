// Offline experiment: production controller + movement feedback, no device I/O.
#include "control/recovered_aim_controller.h"
#include "runtime/motion_feedback_window.h"
#include "observed_reference/recovered_aim_controller.h"
#include <algorithm>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <vector>

using namespace control;
struct Options {
    int mode=1, disturbance=0, render=240;
    double kp=4, ff=0, lead=0, calibration=24, actualDelay=24, gain=.52, age=30, initial=60, segment=4;
    bool exact=false, switched=false, omitAge=false;
};
struct Command { double sent, applied; int count; };
struct Image { double capture, ready, x; bool blank; };
struct Row { double time,capture,error,observed,filtered,anchor,shift,velocity,motion,pending,manual; int id,count,reference; };
struct Result {
    double rms=0, peak=0, tailPeak=0, shiftPeak=0, velocityPeak=0;
    int active=0, reversals=0, mismatches=0;
    std::vector<Row> rows;
};
int64_t stamp(double t) { return 1000000+int64_t(std::llround(t*1e6)); }

Result run(const Options& o) {
    ControllerConfig cfg;
    cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;
    cfg.buckets.byClassId={Bucket::Aim};
    RecoveredPidConfig p;
    p.algorithm=o.mode; p.kpX=float(o.kp); p.kpY=0;
    p.kiX=p.kiY=p.kdX=p.kdY=0; p.feedforwardX=float(o.ff);
    p.leadHalfBox=float(o.lead); p.deadzoneX=p.deadzoneY=2;
    p.smoothMaxPixel=640; p.segmentEnabled=true; p.segment=float(o.segment);
    p.motionPixelsPerCountX=p.motionPixelsPerCountY=float(o.gain);
    p.motionDelayMs=float(o.calibration); p.maskY=true;
    RecoveredAimController ctl; ctl.setConfig(cfg,p);
    if(o.switched) {
        p.algorithm=0;ctl.setConfig(cfg,p);
        for(int k=0;k<90;++k) {
            ControlInput in; in.cross={320,320};in.dtSec=in.trackingDtSec=1./240;
            in.observationTimeUs=stamp(k/240.);in.nowUs=in.observationTimeUs+30000;
            in.candidates={{{350+20*std::sin(k*.1),280,24,80},0,.99}};
            ctl.update(in);
        }
        p.algorithm=o.mode;ctl.setConfig(cfg,p);
    }
    observed_reference::ControllerConfig rc;
    rc.frameWidth=rc.frameHeight=rc.fovWidth=rc.fovHeight=640;
    rc.buckets.byClassId={observed_reference::Bucket::Aim};
    observed_reference::RecoveredPidConfig rp;
    rp.kpX=p.kpX;rp.kpY=0;rp.kiX=rp.kiY=rp.kdX=rp.kdY=0;
    rp.feedforwardX=p.feedforwardX;rp.leadHalfBox=p.leadHalfBox;
    rp.deadzoneX=rp.deadzoneY=2;rp.smoothMaxPixel=p.smoothMaxPixel;
    rp.segmentEnabled=p.segmentEnabled;rp.segment=p.segment;rp.maskY=true;
    rp.motionPixelsPerCountX=rp.motionPixelsPerCountY=p.motionPixelsPerCountX;
    rp.motionDelayMs=p.motionDelayMs;
    observed_reference::RecoveredAimController reference;reference.setConfig(rc,rp);
    runtime::MotionFeedbackWindow feedback;
    std::deque<Image> images; std::deque<Command> pendingCommands;
    std::vector<Command> history;
    Result r;
    double camera=0,lastCapture=-1,lastControl=-1,nextCapture=0,lastReady=0;
    int frame=0,previousSign=0;
    const double duration=8,period=1./240;
    while(nextCapture<duration || !images.empty()) {
        const double delivery=images.empty()?1e10:images.front().ready;
        const bool capture=nextCapture<duration&&nextCapture<=delivery;
        const double t=capture?nextCapture:delivery;
        while(!pendingCommands.empty()&&pendingCommands.front().applied<=t+1e-10) {
            camera+=pendingCommands.front().count*o.gain;pendingCommands.pop_front();
        }
        if(capture) {
            const int k=frame++;
            double noise=0;
            if(o.disturbance==1)noise=.5*std::sin(k*1.73);
            if(o.disturbance==2&&t>=4&&t<4+3*period)noise=2;
            if(o.disturbance==5&&t>=4&&t<4.2)noise=.5*std::sin(k*1.73);
            if(o.disturbance==6&&t>=4&&t<4+period)noise=6;
            const double jitter=o.disturbance==3?7*std::sin(k*.73):
                o.disturbance==7&&t>=4&&t<4.10?20:0;
            const bool blank=(o.disturbance==4&&t>=4&&t<4+period)||
                (o.disturbance==8&&t>=4&&t<4+3*period);
            const double ready=std::max(t+(o.age+jitter)*.001,lastReady+.00001);
            images.push_back({t,ready,o.initial-camera+noise,blank});lastReady=ready;
            nextCapture+=period;
            continue;
        }
        Image im=images.front();images.pop_front();
        // Consumer takes the newest available capture, matching the latest slot.
        while(!images.empty()&&images.front().ready<=t+1e-10) {
            if(images.front().capture>im.capture)im=images.front();
            images.pop_front();
        }
        ControlInput in;in.cross={320,320};
        in.dtSec=lastControl>=0?t-lastControl:period;
        in.trackingDtSec=lastCapture>=0?im.capture-lastCapture:period;
        in.nowUs=stamp(t);in.observationTimeUs=stamp(im.capture);
        if(o.omitAge)in.nowUs=in.observationTimeUs; // Diagnostic ablation only.
        in.captureSequence=in.frameIndex=uint64_t(std::llround(im.capture/period))+1;
        in.detectionFresh=!im.blank;in.detectionFrameFresh=true;
        if(!im.blank)in.candidates={{{308+im.x,280,24,80},0,.99}};
        if(o.exact) {
            for(const auto& c:history) {
                if(lastCapture>=0&&c.applied>lastCapture+1e-10&&c.applied<=im.capture+1e-10)
                    in.motionEventSum.x+=c.count;
                if(c.applied>im.capture+1e-10)in.pendingMotionPx.x+=c.count*o.gain;
            }
        } else {
            in.motionEventSum=feedback.sample(in.observationTimeUs,true,o.calibration);
            in.pendingMotionPx=feedback.pendingCorrection(in.observationTimeUs,o.calibration,o.gain,o.gain);
        }
        const auto a=ctl.update(in);
        observed_reference::ControlInput ri;
        ri.cross={320,320};ri.dtSec=in.dtSec;ri.trackingDtSec=in.trackingDtSec;
        ri.nowUs=in.nowUs;ri.observationTimeUs=in.observationTimeUs;
        ri.captureSequence=in.captureSequence;ri.frameIndex=in.frameIndex;
        ri.detectionFresh=in.detectionFresh;ri.crosshairFresh=true;
        ri.motionEventSum={in.motionEventSum.x,in.motionEventSum.y};
        ri.pendingMotionPx={in.pendingMotionPx.x,in.pendingMotionPx.y};
        for(const auto& c:in.candidates)ri.candidates.push_back({{c.box.x,c.box.y,c.box.w,c.box.h},c.classId,c.confidence});
        const auto b=reference.update(ri);
        if(o.mode==1&&(a.counts.x!=b.counts.x||std::abs(a.controlAnchor.x-b.controlAnchor.x)>1e-8))++r.mismatches;
        const double error=o.initial-camera;
        const double shift=a.hasTarget?a.controlAnchor.x-a.anchor.x:0;
        r.rows.push_back({t,im.capture,error,im.x,a.filteredCenter.x-320,
            a.anchor.x-320,shift,a.trackedVelocity.x,in.motionEventSum.x,in.pendingMotionPx.x,a.leadApplied,
            a.targetId,a.counts.x,b.counts.x});
        if(t>2) {
            r.rms+=error*error;r.peak=std::max(r.peak,std::abs(error));
            r.shiftPeak=std::max(r.shiftPeak,std::abs(shift));
            r.velocityPeak=std::max(r.velocityPeak,std::abs(a.trackedVelocity.x));
            if(t>6)r.tailPeak=std::max(r.tailPeak,std::abs(error));
            if(a.counts.x) {
                ++r.active;const int sign=a.counts.x>0?1:-1;
                if(previousSign&&previousSign!=sign)++r.reversals;
                previousSign=sign;
            }
        }
        if(a.counts.x) {
            const double applied=o.render?std::ceil((t+o.actualDelay*.001)*o.render-1e-9)/o.render:t+o.actualDelay*.001;
            Command c{t,applied,a.counts.x};pendingCommands.push_back(c);history.push_back(c);
            feedback.add({a.counts.x,0,stamp(t),0});
        }
        lastCapture=im.capture;lastControl=t;
    }
    const auto n=std::count_if(r.rows.begin(),r.rows.end(),[](const auto& row){return row.time>2;});
    r.rms=std::sqrt(r.rms/std::max(ptrdiff_t(1),n));return r;
}

void trace(const std::filesystem::path& file,const Result& r) {
    std::ofstream f(file);f<<std::setprecision(10);
    f<<"time,capture,true_error,observed_error,filtered_error,base_anchor,shift,velocity,feedback_counts,pending_px,manual_lead,target_id,output,reference_output\n";
    for(const auto& x:r.rows)f<<x.time<<','<<x.capture<<','<<x.error<<','<<x.observed<<','<<x.filtered<<','<<x.anchor<<','<<x.shift<<','<<x.velocity<<','<<x.motion<<','<<x.pending<<','<<x.manual<<','<<x.id<<','<<x.count<<','<<x.reference<<'\n';
}
int main(int argc,char** argv) {
    const std::filesystem::path out=argc>1?argv[1]:".";
    std::ofstream summary(out/"observed-jitter-summary.csv");
    summary<<"case,mode,kp,ff,lead,calibration_ms,actual_ms,render_hz,gain,disturbance,exact,switched,rms_px,peak_px,tail_peak_px,shift_peak_px,velocity_peak,nonzero_outputs,reversals,reference_mismatches\n";
    int id=0;
    for(int mode:{0,1,2})for(double kp:{4.,2.,1.})for(double ff:{0.,.05})
    for(double lead:{0.,1.})for(double cal:{-1.,24.})for(int render:{120,240})
    for(int disturbance:{0,1,2,3,4}) {
        Options o;o.mode=mode;o.kp=kp;o.ff=ff;o.lead=lead;o.calibration=cal;o.render=render;o.disturbance=disturbance;
        const auto r=run(o);++id;
        summary<<id<<','<<mode<<','<<kp<<','<<ff<<','<<lead<<','<<cal<<','<<o.actualDelay<<','<<render<<','<<o.gain<<','<<disturbance<<",0,0,"<<r.rms<<','<<r.peak<<','<<r.tailPeak<<','<<r.shiftPeak<<','<<r.velocityPeak<<','<<r.active<<','<<r.reversals<<','<<r.mismatches<<'\n';
        if(mode==1&&ff==0&&kp==2&&lead==1&&render==120&&(disturbance==0||disturbance==2))
            trace(out/("observed-jitter-case-"+std::to_string(id)+".csv"),r);
    }
    Options base;base.kp=2;base.ff=0;base.lead=1;base.render=120;base.disturbance=2;
    for(bool exact:{false,true})for(bool switched:{false,true}) {
        base.exact=exact;base.switched=switched;const auto r=run(base);
        trace(out/("observed-jitter-control-"+std::to_string(int(exact))+"-"+std::to_string(int(switched))+".csv"),r);
        std::cout<<"control exact="<<exact<<" switched="<<switched<<" rms="<<r.rms<<" peak="<<r.peak<<" tail="<<r.tailPeak<<" reversals="<<r.reversals<<" reference_mismatches="<<r.mismatches<<'\n';
    }
    std::ofstream focused(out/"observed-jitter-focused.csv");
    focused<<"case,mode,kp,ff,lead,calibration_ms,actual_ms,render_hz,gain,disturbance,exact,rms_px,peak_px,tail_peak_px,shift_peak_px,velocity_peak,nonzero_outputs,reversals,reference_mismatches\n";
    int fi=0;
    for(int mode:{0,1,2})for(double kp:{4.,2.,1.})for(double lead:{0.,1.})
    for(double cal:{-1.,16.,24.,32.})for(double act:{16.,24.,32.})
    for(int disturbance:{2,5,6}) {
        Options o;o.mode=mode;o.kp=kp;o.ff=0;o.lead=lead;o.calibration=cal;
        o.actualDelay=act;o.render=120;o.disturbance=disturbance;o.initial=.32;
        const auto r=run(o);++fi;
        focused<<fi<<','<<mode<<','<<kp<<",0,"<<lead<<','<<cal<<','<<act<<",120,"<<o.gain<<','<<disturbance<<",0,"<<r.rms<<','<<r.peak<<','<<r.tailPeak<<','<<r.shiftPeak<<','<<r.velocityPeak<<','<<r.active<<','<<r.reversals<<','<<r.mismatches<<'\n';
        if(mode==1&&kp==2&&((cal==24&&act==32&&disturbance==6)||
            (cal==-1&&act==24&&disturbance==2)))
            trace(out/("observed-jitter-focused-"+std::to_string(fi)+".csv"),r);
    }
    // One clean paired experiment: identical initial state and detector pulse.
    // Ideal feedback is a diagnostic oracle, not a proposed hardware feature.
    Options paired;paired.kp=2;paired.ff=0;paired.lead=1;paired.calibration=-1;
    paired.actualDelay=24;paired.render=120;paired.disturbance=2;paired.initial=.32;
    const auto failing=run(paired);
    trace(out/"observed-jitter-paired-original.csv",failing);
    paired.switched=true;
    const auto switched=run(paired);
    trace(out/"observed-jitter-paired-switched.csv",switched);
    if(failing.rows.size()!=switched.rows.size())return 2;
    for(size_t k=0;k<failing.rows.size();++k) {
        const auto& a=failing.rows[k];const auto& b=switched.rows[k];
        if(a.count!=b.count||a.id!=b.id||a.error!=b.error||a.shift!=b.shift||a.velocity!=b.velocity)return 3;
    }
    paired.switched=false;paired.exact=true;
    const auto ideal=run(paired);trace(out/"observed-jitter-paired-ideal.csv",ideal);
    paired.exact=false;paired.lead=0;
    const auto noLead=run(paired);trace(out/"observed-jitter-paired-no-lead.csv",noLead);
    paired.lead=1;paired.disturbance=0;
    const auto quiet=run(paired);trace(out/"observed-jitter-paired-quiet.csv",quiet);
    const auto prePulse=std::count_if(failing.rows.begin(),failing.rows.end(),[](const auto& row){return row.time<4&&row.count;});
    if(prePulse||quiet.active||failing.mismatches)return 4;
    std::cout<<"PAIRED pre-pulse nonzero="<<prePulse<<" quiet nonzero="<<quiet.active
        <<" production reference mismatches="<<failing.mismatches<<" switched trace identical=true\n";
    std::cout<<"PAIRED original peak="<<failing.peak<<" no_lead peak="<<noLead.peak<<" ideal peak="<<ideal.peak<<'\n';
    std::cout<<"Completed "<<id<<" offline scenarios; production controller sources unchanged.\n";
    std::cout<<"Completed "<<fi<<" initially stationary pulse/mismatched-delay scenarios.\n";
    std::ofstream actual(out/"observed-jitter-user-settings.csv");
    actual<<"case,mode,kp,ff,lead,calibration_ms,actual_ms,render_hz,gain,age_ms,initial_px,disturbance,rms_px,peak_px,tail_peak_px,shift_peak_px,nonzero_outputs,reversals,reference_mismatches\n";
    int ui=0;
    for(int mode:{0,1,2})for(double kp:{4.,2.})for(double ff:{0.,.05})
    for(double act:{8.,16.,20.,23.,28.,32.})for(int render:{60,120,144,240})
    for(double age:{10.,30.,50.})for(int disturbance:{0,2,3,5,6,7,8}) {
        Options o;o.mode=mode;o.kp=kp;o.ff=ff;o.lead=1;o.calibration=23;
        o.actualDelay=act;o.render=render;o.gain=.345;o.age=age;o.segment=5;
        o.disturbance=disturbance;o.initial=.32;
        const auto r=run(o);++ui;
        actual<<ui<<','<<mode<<','<<kp<<','<<ff<<",1,23,"<<act<<','<<render<<",0.345,"<<age<<",0.32,"<<disturbance<<','<<r.rms<<','<<r.peak<<','<<r.tailPeak<<','<<r.shiftPeak<<','<<r.active<<','<<r.reversals<<','<<r.mismatches<<'\n';
        if(mode==1&&kp==2&&ff==0&&act==23&&render==120&&age==30)
            trace(out/("observed-jitter-user-"+std::to_string(disturbance)+".csv"),r);
    }
    std::cout<<"Completed "<<ui<<" user-settings scenarios: 23ms, .345px/count, segment5, lead1.\n";
    std::ofstream isolation(out/"observed-jitter-isolation.csv");
    isolation<<"variant,kp,ff,calibration_ms,age_ms,actual_ms,omit_age,ideal_feedback,lead,rms_px,peak_px,tail_peak_px,shift_peak_px,nonzero_outputs,reversals,reference_mismatches\n";
    for(int variant=0;variant<10;++variant) {
        Options o;o.kp=4;o.ff=0;o.lead=1;o.calibration=23;o.actualDelay=28;
        o.render=144;o.gain=.345;o.age=50;o.segment=5;o.disturbance=2;o.initial=.32;
        if(variant==1)o.ff=.05;
        if(variant==2){o.kp=2;o.ff=.05;}
        if(variant==3)o.kp=2;
        if(variant==4)o.omitAge=true;
        if(variant==5)o.exact=true;
        if(variant==6)o.lead=0;
        if(variant==7)o.calibration=32;
        if(variant==8)o.age=30;
        if(variant==9)o.switched=true;
        const auto r=run(o);trace(out/("observed-jitter-isolation-"+std::to_string(variant)+".csv"),r);
        isolation<<variant<<','<<o.kp<<','<<o.ff<<','<<o.calibration<<','<<o.age<<','<<o.actualDelay<<','<<o.omitAge<<','<<o.exact<<','<<o.lead<<','<<r.rms<<','<<r.peak<<','<<r.tailPeak<<','<<r.shiftPeak<<','<<r.active<<','<<r.reversals<<','<<r.mismatches<<'\n';
    }
    std::cout<<"Completed 10 calibrated observation-age/feedback isolation experiments.\n";
}
