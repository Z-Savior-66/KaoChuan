#define main archived_ballistic_main
#include "test_ballistic.cpp"
#undef main
#include "ballistic-trial/reference/recovered_aim_controller.h"

void independentTracking(){
    using namespace control;
    for(int fps:{60,120,240,480}){
        BallisticLead off,on;ballistic_trial_reference::BallisticLead previous;
        RecoveredPidConfig p;p.algorithm=3;p.ballisticStrength=p.ballisticStrengthY=0;
        ballistic_trial_reference::RecoveredPidConfig old;old.algorithm=3;old.ballisticStrength=old.ballisticStrengthY=0;
        for(int k=0;k<fps*3;++k){const double t=double(k)/fps;
            auto varied=p;varied.ballisticStrength=float((k/17)%6);varied.ballisticStrengthY=float((k/23)%6);
            const Box box{220+2*std::sin(t*17),140+std::sin(t*11),12,20+2*std::sin(t*9)};
            const Vec2 motion{.4+std::sin(t*3)/fps,.2};const auto stamp=1000000+int64_t(k*1e6/fps);
            const auto a=off.update(box,motion,416,320,p,1./fps,stamp,true),b=on.update(box,motion,416,320,varied,1./fps,stamp,true);
            const auto c=previous.update({box.x,box.y,box.w,box.h},{motion.x,motion.y},416,320,old,1./fps,stamp,true);
            near(a.velocity.x,c.velocity.x,"previous no-lead FF X exact");near(a.velocity.y,c.velocity.y,"previous no-lead FF Y exact");
            near(a.velocity.x,b.velocity.x,"prediction knobs cannot alter FF X");near(a.velocity.y,b.velocity.y,"prediction knobs cannot alter FF Y");
            near(b.responseConfidence.x,1,"prediction cannot attenuate P X");near(b.responseConfidence.y,1,"prediction cannot attenuate P Y");
        }
    }
    // Full no-lead control path, including a three-frame observation gap.
    ControllerConfig cfg;ballistic_trial_reference::ControllerConfig rcfg;
    cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=rcfg.frameWidth=rcfg.frameHeight=rcfg.fovWidth=rcfg.fovHeight=640;
    cfg.buckets.byClassId={Bucket::Aim};rcfg.buckets.byClassId={ballistic_trial_reference::Bucket::Aim};
    RecoveredPidConfig p;p.algorithm=3;p.ballisticStrength=p.ballisticStrengthY=0;p.kpX=2;p.feedforwardX=.02;p.followX=3;
    ballistic_trial_reference::RecoveredPidConfig rp;rp.algorithm=3;rp.ballisticStrength=rp.ballisticStrengthY=0;rp.kpX=2;rp.feedforwardX=.02;rp.followX=3;
    RecoveredAimController current;ballistic_trial_reference::RecoveredAimController previous;current.setConfig(cfg,p);previous.setConfig(rcfg,rp);
    for(int k=0;k<800;++k){ControlInput in;ballistic_trial_reference::ControlInput ri;
        in.cross={320,320};ri.cross={320,320};in.dtSec=in.trackingDtSec=ri.dtSec=ri.trackingDtSec=.005;
        in.nowUs=in.observationTimeUs=ri.nowUs=ri.observationTimeUs=1000000+k*5000;
        in.detectionFresh=ri.detectionFresh=in.detectionFrameFresh=ri.detectionFrameFresh=true;
        in.motionEventSum={std::sin(k*.3),0};ri.motionEventSum={in.motionEventSum.x,0};
        if(k<300||k>302){const double x=300+10*std::sin(k*.03);in.candidates={{{x,250,20,60},0,.99}};ri.candidates={{{x,250,20,60},0,.99}};}
        const auto a=current.update(in);const auto b=previous.update(ri);equal(a,b);
    }
    std::cout<<"PASS fixed no-prediction tracking: FF, P authority and full-controller output parity\n";
}

void construction(){
    using namespace control;
    for(int fps:{60,120,240,480}){
        for(double height:{16.,64.,256.}){
            BallisticLead lead;RecoveredPidConfig p;p.algorithm=3;BallisticLead::Result r;
            for(int k=0;k<fps*3;++k)r=lead.update({300,200,12,height},{100./fps,-50./fps},640,640,p,1./fps,1000000+int64_t(k*1e6/fps),true);
            const double forecast=BallisticLead::forecastSeconds(1,height/640);
            near(r.applied,100*forecast,"new curve steady X",.03);near(r.appliedY,-50*forecast,"new curve steady Y",.03);
            check(r.predictionMs<=600&&r.limit==128,"internal safety bounds");
        }
        BallisticLead next;ballistic_trial_reference::BallisticLead previous;
        RecoveredPidConfig p;p.algorithm=3;p.ballisticStrength=p.ballisticStrengthY=.525f;
        ballistic_trial_reference::RecoveredPidConfig old;old.algorithm=3;old.ballisticStrength=old.ballisticStrengthY=.225f;
        old.ballisticMaxTimeMs=1500;int current90=-1,old90=-1;
        for(int k=0;k<fps;++k){const auto stamp=1000000+int64_t(k*1e6/fps);
            const auto a=next.update({300,250,8,16},{100./fps,0},640,640,p,1./fps,stamp,true);
            const auto b=previous.update({300,250,8,16},{100./fps,0},640,640,old,1./fps,stamp,true);
            if(current90<0&&a.applied>=.9*18)current90=k;
            if(old90<0&&b.applied>=.9*18)old90=k;
        }
        check(current90>=0&&current90<=old90,"same-size lead builds no slower");
        std::cout<<"BUILD90 fps="<<fps<<" old_ms="<<old90*1000./fps<<" new_ms="<<current90*1000./fps<<'\n';
    }
    // Selection can lose its ID after three frames while the actual tracker
    // still retains the same target. Preserve forecast only, never output.
    ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;cfg.buckets.byClassId={Bucket::Aim};
    RecoveredPidConfig p;p.algorithm=3;RecoveredAimController c;c.setConfig(cfg,p);int stamp=1000000;
    const auto frame=[&](bool visible,double x=316){ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=.01;
        in.nowUs=in.observationTimeUs=stamp+=10000;in.detectionFrameFresh=in.detectionFresh=true;
        in.motionEventSum={1/p.motionPixelsPerCountX,0};if(visible)in.candidates={{{x,300,8,16},0,.99}};
        return c.update(in);};
    ControlOutput out;for(int k=0;k<200;++k)out=frame(true);const auto initial=out;
    for(int k=0;k<3;++k){out=frame(false);check(!out.hasTarget&&out.counts.x==0,"blank frame cannot output stale lead");}
    out=frame(true);check(out.targetId==initial.targetId,"same tracker identity after three missing observations");
    std::cout<<"GAP before="<<initial.leadApplied<<" after="<<out.leadApplied<<'\n';
    near(out.leadApplied,initial.leadApplied,"no three-frame disappearance/rebuild",.1);
    c.reset();out=frame(true);near(out.leadApplied,0,"explicit reset clears forecast");
    for(int k=0;k<200;++k)out=frame(true);out=frame(true,100);near(out.leadApplied,0,"different target does not inherit lead");
    std::cout<<"PASS construction, smaller near forecast, internal bounds, gap retention and genuine resets\n";
}

void simpleSettings(){
    using namespace control;
    QWidget panel;auto* controls=createBallisticControls("trial",&panel);
    check(!controls->findChild<QDoubleSpinBox*>("trialBallisticStrength")->isHidden(),"X main knob visible");
    check(!controls->findChild<QDoubleSpinBox*>("trialBallisticStrengthY")->isHidden(),"Y main knob visible");
    check(controls->findChild<QDoubleSpinBox*>("trialBallisticMaxTime")->isHidden(),"legacy cap not a tuning knob");
    near(controls->findChild<QDoubleSpinBox*>("trialBallisticStrength")->singleStep(),.005,"fine small-lead steps");
    RecoveredPidConfig p;p.algorithm=3;p.ballisticRevision=1;p.ballisticMaxTimeMs=0;p.ballisticStrengthY=.4;
    near(simpleBallisticProfile(p).ballisticStrengthY,0,"old shared zero-time disables both axes");
    p.ballisticMaxTimeMsY=750;p.ballisticMaxOffsetPercentY=50;
    auto legacy=aim_controller_file::bank(p);RecoveredPidConfig read;QString error;
    check(aim_controller_file::readBank(legacy,read,error,true),"new profile roundtrip");near(read.ballisticStrength,0,"legacy zero-cap disable preserved");near(read.ballisticStrengthY,.4,"legacy other axis stays enabled",1e-6);
    Config source;source.hotkeys.resize(1);for(int bank=0;bank<3;++bank){auto& store=source.hotkeys[0].pid_parameters[bank];store.seed(hotkey_pid::active(source.hotkeys[0],bank));
        for(int mode=0;mode<4;++mode){store.algorithms[mode].ballisticStrength=.2f+bank*.1f;store.algorithms[mode].ballisticStrengthY=.1f+mode*.1f;}
        hotkey_pid::active(source.hotkeys[0],bank)=store.algorithms[3];}
    QTemporaryDir temp;const auto ini=temp.filePath("profile.ini");check(source.saveConfig(ini.toStdString()),"revision INI save");Config loaded;check(loaded.loadConfig(ini.toStdString()),"revision INI reopen");
    for(int bank=0;bank<3;++bank)for(int mode=0;mode<4;++mode){const auto a=hotkey_pid::snapshot(source.hotkeys[0],bank).algorithms[mode],b=hotkey_pid::snapshot(loaded.hotkeys[0],bank).algorithms[mode];
        near(a.ballisticStrength,b.ballisticStrength,"12 X values retained");near(a.ballisticStrengthY,b.ballisticStrengthY,"12 Y values retained");near(b.ballisticRevision,2,"new revision persists");}
    const auto json=temp.filePath("profile.json");HotkeyProfile imported;
    check(aim_controller_file::save(json,source.hotkeys[0],error),"revision JSON save");
    check(aim_controller_file::load(json,imported,error),"revision JSON reopen");
    for(int bank=0;bank<3;++bank)for(int mode=0;mode<4;++mode){const auto a=hotkey_pid::snapshot(source.hotkeys[0],bank).algorithms[mode],b=hotkey_pid::snapshot(imported,bank).algorithms[mode];
        near(a.ballisticStrength,b.ballisticStrength,"12 JSON X values retained");near(a.ballisticStrengthY,b.ballisticStrengthY,"12 JSON Y values retained");near(b.ballisticRevision,2,"JSON revision persists");}
    BallisticLead a,b;RecoveredPidConfig config;config.algorithm=3;config.ballisticStrengthY=.5;
    for(int k=0;k<300;++k){auto varied=config;varied.ballisticStrength=float((k/10)%6);
        const auto x=a.update({200,150,12,20},{.2,.3},416,320,config,.005,1000000+k*5000,true);
        const auto y=b.update({200,150,12,20},{.2,.3},416,320,varied,.005,1000000+k*5000,true);
        near(x.appliedY,y.appliedY,"X tuning cannot alter Y forecast");}
    std::cout<<"PASS two visible knobs, fine steps, legacy disabled migration and twelve independent banks\n";
}

int main(int argc,char** argv){QApplication app(argc,argv);try{
    QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/msyh.ttc"));app.setFont(QFont(QStringLiteral("Microsoft YaHei"),10));
    independentTracking();construction();simpleSettings();oldParity();switching();persistenceAndUi(app,argc>1?argv[1]:nullptr);
    std::cout<<"PASS ballistic trial: "<<checks<<" checks\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
