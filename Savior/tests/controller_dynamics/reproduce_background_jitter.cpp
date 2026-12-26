// Offline experiment using the production controller. No hardware I/O.
#include "control/recovered_aim_controller.h"
#include "runtime/motion_feedback_window.h"
#include "detector/raw_yolo_postprocess.h"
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
    std::string name;
    int mode=1, world=0, kind=0, drop=0, fps=240, hz=12;
    double dx=160,dy=0,w=24,h=80,confidence=.96,age=30,actual=23,render=240,lead=1,ff=.05,kp=4;
    bool closed=false,reverseOrder=false,nms=false;
};
struct Row {
    double time=0,real=0,falseX=0,falseY=0,anchor=0,control=0,velocity=0,shift=0,pending=0,motion=0,boxX=0,boxY=0,boxW=0,boxH=0;
    int frame=0,present=0,realPresent=0,id=-1,cls=-1,output=0,selectedFalse=0;
};
struct Result {
    Options o;
    std::vector<Row> rows;
    int idChanges=0,nonzero=0,reversals=0,falseFrames=0;
    double peakAnchor=0,peakControl=0,peakVelocity=0,peakTrueError=0,tailTrueError=0,rms=0;
};
struct Command { double apply=0;int counts=0; };
struct Image { int frame=0;double capture=0,ready=0,camera=0; };
int64_t stamp(double t){return 1000000+int64_t(std::llround(t*1e6));}
Result run(const Options& o) {
    ControllerConfig cfg;
    cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;
    cfg.buckets.byClassId={Bucket::Aim,Bucket::Aim};
    cfg.selector.minConfByClassId={.5,.5};
    cfg.world.enabled=o.world!=0;cfg.worldContext="background-jitter";
    cfg.classPriorityById=o.kind==7?std::vector<int>{1,0}:std::vector<int>{0,0};
    RecoveredPidConfig p;
    p.algorithm=o.mode;p.kpX=float(o.kp);p.kpY=0;p.kiX=p.kiY=p.kdX=p.kdY=0;
    p.feedforwardX=float(o.ff);p.leadHalfBox=float(o.lead);
    p.deadzoneX=p.deadzoneY=2;p.smoothMaxPixel=640;
    p.segmentEnabled=true;p.segment=5;p.maskY=true;
    p.motionDelayMs=23;p.motionPixelsPerCountX=p.motionPixelsPerCountY=.345f;
    RecoveredAimController ctl;ctl.setConfig(cfg,p);
    RecoveredDualTracker diagnostic;diagnostic.setFrameSize(640,640);diagnostic.setMotionConversion({.345,.345});
    runtime::MotionFeedbackWindow feedback;
    std::deque<Command> commands;std::deque<Image> images;
    Result r;r.o=o;
    const double dt=1./o.fps,duration=5.;
    double nextCapture=0,camera=0,lastCapture=-1,lastUpdate=-1;
    int frame=0,lastId=-1,lastSign=0,n=0;
    while(nextCapture<duration||!images.empty()) {
        const bool capture=nextCapture<duration&&(images.empty()||nextCapture<=images.front().ready);
        const double t=capture?nextCapture:images.front().ready;
        while(!commands.empty()&&commands.front().apply<=t+1e-10){camera+=commands.front().counts*.345;commands.pop_front();}
        if(capture){images.push_back({frame++,nextCapture,nextCapture+o.age*.001,camera});nextCapture+=dt;continue;}
        const Image im=images.front();images.pop_front();
        const bool active=im.capture>=1.0&&im.capture<4.0;
        bool present=false;
        if(active&&o.kind) {
            if(o.kind==1||o.kind==7||o.kind==8||o.kind==13||o.kind==14)present=true;
            else if(o.kind==12)present=im.capture<1.+3*dt;
            else present=(int(std::floor((im.capture-1.)*o.hz*2+1e-6))%2)==0;
        }
        bool realPresent=true;
        if(o.drop&&active){const int period=std::max(o.drop+1,o.fps/6);realPresent=(im.frame%period)>=o.drop;}
        const double real=320.-im.camera;
        Candidate a{{real-12,280,24,80},0,.9};
        Candidate b{{real+o.dx-o.w*.5,320+o.dy-o.h*.5,o.w,o.h},o.kind==7||o.kind==11?1:0,o.confidence};
        if(o.kind==14&&(int(std::floor((im.capture-1.)*o.hz*2+1e-6))%2))b.confidence=.86;
        ControlInput in;in.cross={320,320};in.dtSec=lastUpdate<0?dt:t-lastUpdate;
        in.trackingDtSec=lastCapture<0?dt:im.capture-lastCapture;
        in.nowUs=stamp(t);in.observationTimeUs=stamp(im.capture);in.captureSequence=in.frameIndex=im.frame+1;
        in.detectionFresh=in.detectionFrameFresh=in.crosshairFresh=true;
        if(realPresent)in.candidates.push_back(a);
        if(present)in.candidates.push_back(b);
        if((o.reverseOrder||o.kind==8)&&(im.frame%2))std::reverse(in.candidates.begin(),in.candidates.end());
        if(o.nms) {
            std::vector<detector::RawYoloCandidate> raw,selected;
            for(const auto& c:in.candidates)raw.push_back({float(c.box.x),float(c.box.y),float(c.box.x+c.box.w),
                float(c.box.y+c.box.h),float(c.confidence),c.classId,int(raw.size())});
            detector::nms_raw_yolo(raw,.5f,20,selected);
            in.candidates.clear();
            for(const auto& c:selected)in.candidates.push_back({{c.x1,c.y1,c.x2-c.x1,c.y2-c.y1},c.class_id,c.score});
        }
        in.motionEventSum=feedback.sample(in.observationTimeUs,true,23);
        in.pendingMotionPx=feedback.pendingCorrection(in.observationTimeUs,23,.345,.345);
        const auto tracks=diagnostic.update(in.candidates,in.trackingDtSec,in.motionEventSum);
        const auto out=ctl.update(in);
        Row row;row.frame=im.frame;row.time=t;row.present=present;row.realPresent=realPresent;
        row.real=real-320;row.falseX=b.box.centerX()-320;row.falseY=b.box.centerY()-320;
        row.id=out.targetId;row.cls=out.targetClassId;row.output=out.counts.x;
        row.anchor=out.anchor.x-320;row.control=out.controlAnchor.x-320;row.velocity=out.trackedVelocity.x;
        row.shift=out.controlAnchor.x-out.anchor.x;row.pending=in.pendingMotionPx.x;row.motion=in.motionEventSum.x;
        row.boxX=out.targetBox.x;row.boxY=out.targetBox.y;row.boxW=out.targetBox.w;row.boxH=out.targetBox.h;
        row.selectedFalse=0;
        // Recover the exact incoming rectangle behind the public filtered box.
        // For world mode the ID is remapped, so compare box geometry instead.
        for(const auto& track:tracks)if((!o.world&&track.id==out.targetId)||
            (o.world&&std::abs(track.box.x-out.targetBox.x)<1e-8&&std::abs(track.box.w-out.targetBox.w)<1e-8)) {
            const double da=(track.observedBox.center()-a.box.center()).normSq();
            const double db=(track.observedBox.center()-b.box.center()).normSq();
            if(present&&db+1e-8<da)row.selectedFalse=1;
        }
        r.rows.push_back(row);
        if(im.capture>=1.) {
            ++n;
            r.peakTrueError=std::max(r.peakTrueError,std::abs(row.real));
            if(im.capture>=4.5)r.tailTrueError=std::max(r.tailTrueError,std::abs(row.real));
            if(out.hasTarget){r.peakAnchor=std::max(r.peakAnchor,std::abs(row.anchor));r.peakControl=std::max(r.peakControl,std::abs(row.control));}
            r.peakVelocity=std::max(r.peakVelocity,std::abs(row.velocity));
            if(out.targetId>=0&&lastId>=0&&out.targetId!=lastId)++r.idChanges;
            if(out.targetId>=0)lastId=out.targetId;
            if(row.output){++r.nonzero;const int sign=row.output>0?1:-1;if(lastSign&&lastSign!=sign)++r.reversals;lastSign=sign;}
            r.falseFrames+=row.selectedFalse;
        }else if(out.targetId>=0)lastId=out.targetId;
        if(o.closed&&out.counts.x){
            const double apply=o.render>0?std::ceil((t+o.actual*.001)*o.render-1e-9)/o.render:t+o.actual*.001;
            commands.push_back({apply,out.counts.x});feedback.add({out.counts.x,0,stamp(t),0});
        }
        lastCapture=im.capture;lastUpdate=t;
    }
    // True target starts at crosshair centre; only simulated camera movement
    // contributes to the physical error. All other motion is synthetic detection.
    r.rms=0;for(const auto& row:r.rows)if(row.time>=1.+o.age*.001)r.rms+=row.real*row.real;
    r.rms=std::sqrt(r.rms/std::max(1,n));return r;
}
void trace(const std::filesystem::path& out,const Result& r) {
    std::ofstream f(out/(r.o.name+".csv"));f<<std::setprecision(12);
    f<<"frame,time,real_error,false_x,false_y,false_present,real_present,target_id,class_id,output,base_anchor,control_anchor,velocity,shift,pending_px,feedback_counts,selected_false,box_x,box_y,box_w,box_h\n";
    for(const auto& x:r.rows)f<<x.frame<<','<<x.time<<','<<x.real<<','<<x.falseX<<','<<x.falseY<<','<<x.present<<','<<x.realPresent<<','<<x.id<<','<<x.cls<<','<<x.output<<','<<x.anchor<<','<<x.control<<','<<x.velocity<<','<<x.shift<<','<<x.pending<<','<<x.motion<<','<<x.selectedFalse<<','<<x.boxX<<','<<x.boxY<<','<<x.boxW<<','<<x.boxH<<'\n';
}
int main(int argc,char** argv) {
    const std::filesystem::path out=argc>1?argv[1]:".";
    std::ofstream s(out/"summary.csv");
    s<<"case,mode,world,kind,closed,dx,dy,width,height,confidence,drop,hz,age_ms,actual_ms,render_hz,lead,ff,id_changes,false_selected_frames,nonzero_outputs,reversals,peak_base_px,peak_control_px,peak_velocity,peak_true_error_px,rms_true_error_px,tail_true_error_px,kp,nms\n";
    int cases=0;
    auto emit=[&](Options o,bool save){const auto r=run(o);++cases;
        s<<o.name<<','<<o.mode<<','<<o.world<<','<<o.kind<<','<<o.closed<<','<<o.dx<<','<<o.dy<<','<<o.w<<','<<o.h<<','<<o.confidence<<','<<o.drop<<','<<o.hz<<','<<o.age<<','<<o.actual<<','<<o.render<<','<<o.lead<<','<<o.ff<<','<<r.idChanges<<','<<r.falseFrames<<','<<r.nonzero<<','<<r.reversals<<','<<r.peakAnchor<<','<<r.peakControl<<','<<r.peakVelocity<<','<<r.peakTrueError<<','<<r.rms<<','<<r.tailTrueError<<','<<o.kp<<','<<o.nms<<'\n';
        if(save)trace(out,r);
    };
    for(int mode:{0,1,2})for(int world:{0,1})for(bool closed:{false,true})for(int kind:{0,1,2,3,4,5,6,7,8,9,10,11,12,13,14}) {
        Options o;o.mode=mode;o.world=world;o.closed=closed;o.kind=kind;
        o.name="case-m"+std::to_string(mode)+"-w"+std::to_string(world)+"-c"+std::to_string(closed)+"-k"+std::to_string(kind);
        if(kind==3||kind==9||kind==13||kind==14){o.dx=6;}
        if(kind==4||kind==10){o.dx=18;}
        if(kind==5||kind==11){o.dx=8;o.dy=-35;o.w=8;o.h=12;}
        if(kind==6){o.drop=3;}
        if(kind==9||kind==10)o.confidence=.2;
        if(kind==12){o.dx=6;}
        emit(o,true);
    }
    int serial=0;
    for(int world:{0,1})for(double dx:{4.,8.,12.,18.,30.,80.,160.})for(double dy:{0.,-35.})
    for(int kind:{1,2,3})for(int hz:{5,30})for(int drop:{0,1,4}) {
        Options o;o.mode=1;o.world=world;o.closed=true;o.dx=dx;o.dy=dy;o.kind=kind;o.hz=hz;o.drop=drop;
        if(kind==3){o.w=8;o.h=12;}
        o.name="sweep-"+std::to_string(serial++);emit(o,false);
    }
    int timing=0;
    for(double age:{10.,30.,50.})for(double actual:{23.,28.})for(double render:{0.,144.,240.})
    for(double lead:{0.,1.})for(double ff:{0.,.05})for(int kind:{0,3,12}) {
        Options o;o.name="timing-"+std::to_string(timing++);o.kind=kind;o.dx=6;o.closed=true;
        o.age=age;o.actual=actual;o.render=render;o.lead=lead;o.ff=ff;emit(o,true);
    }
    int ablation=0;
    for(bool nms:{false,true})for(bool closed:{false,true})for(double kp:{2.,4.})for(double ff:{0.,.05})for(double lead:{0.,1.}) {
        Options o;o.name="ablation-"+std::to_string(ablation++);o.kind=14;o.dx=6;o.closed=closed;
        o.kp=kp;o.ff=ff;o.lead=lead;o.render=0;o.nms=nms;emit(o,true);
    }
    std::cout<<"PASS completed "<<cases<<" deterministic background-candidate scenarios; production controller, no device I/O\n";
}
