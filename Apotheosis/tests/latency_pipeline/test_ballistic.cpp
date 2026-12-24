#include "config/config.h"
#include "control/recovered_aim_controller.h"
#include "runtime/pid_runtime_state.h"
#include "ballistic-reference/recovered_aim_controller.h"
#include "widgets/AimControllerFile.h"
#include "widgets/PidAlgorithmSelector.h"
#include "widgets/BallisticControls.h"
#include <QApplication>
#include <QTemporaryDir>
#include <QImage>
#include <QFontDatabase>
#include <iostream>
#include <mutex>
#include <set>
#include <limits>

Config config;std::recursive_mutex configMutex;
int checks=0;
void check(bool ok,const char* why){++checks;if(!ok){std::cerr<<"FAIL "<<why<<'\n';throw std::runtime_error(why);}}
void near(double a,double b,const char* why,double eps=1e-7){check(std::isfinite(a)&&std::isfinite(b)&&std::abs(a-b)<eps,why);}
#include "ballistic_smoothing_check.h"
#include "ballistic_xy_check.h"
#include "ballistic_axes_check.h"

namespace control {
struct ControllerIsolationProbe {
    static void owners(RecoveredAimController& c){
#define OWN(field) check(std::set<const void*>{&c.classic_.field,&c.observed_.field,&c.classicTest_.field,&c.ballistic_.field}.size()==4,"four independent " #field)
        OWN(tracker_);OWN(worldMemory_);OWN(switchPolicy_);OWN(pid_);OWN(compensator_);OWN(smithLead_);
        OWN(leadError_);OWN(observedVelocity_);OWN(observedLeadMotion_);OWN(observedLead_);OWN(observedSmith_);
        OWN(ballisticLead_);OWN(deadzoneX_);OWN(deadzoneY_);OWN(fov_);OWN(anchorMotion_);OWN(regionCycle_);OWN(macroCarry_);
#undef OWN
    }
    static void warmBallistic(RecoveredAimController& c,const ControllerConfig& cfg,RecoveredPidConfig p){
        p.algorithm=3;c.ballistic_.setConfig(cfg,p);
        for(int k=0;k<100;++k){ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=.01;
            in.nowUs=in.observationTimeUs=1000000+k*10000;in.candidates={{{100.+k,280,20,60},0,.99}};c.ballistic_.update(in);}
    }
};
}

void forecast(){
    using namespace control;
    RecoveredPidConfig p;p.algorithm=3;p.ballisticMaxOffsetPercent=100;
    const auto steady=[&](double speed,double height,double width,int fps){
        BallisticLead lead;BallisticLead::Result r;
        for(int k=0;k<fps*2;++k)r=lead.update({300,250,width,height},{speed/fps,0},640,640,p,1./fps,1000000+int64_t(k*1000000./fps),true);
        return r;
    };
    for(int fps:{60,120,240,480}){
        const auto close=steady(100,256,80,fps),middle=steady(100,64,20,fps),far=steady(100,16,8,fps);
        near(close.predictionMs,50,"near horizon");near(middle.predictionMs,200,"middle horizon");near(far.predictionMs,750,"far time protection");
        near(close.applied,5,"near does not inherit distant lead",.01);near(middle.applied,20,"middle velocity times horizon",.01);
        near(far.applied,75,"far exceeds fixed box bound",.01);check(far.applied>2.5*8,"far exceeds even old strength-5 cap");
        const auto fast=steady(600,64,20,fps);near(fast.applied,120,"higher speed retains linear prediction",.01);
        near(steady(100,64,5,fps).applied,middle.applied,"forecast does not depend on width",.01);
        near(steady(1280,256,80,fps).applied,steady(320,64,20,fps).applied,"same physical angular-scale scenario across distance",.01);
    }
    p.ballisticMaxOffsetPercent=5;auto limited=steady(600,64,20,240);
    check(limited.flags&BallisticLead::OffsetLimit,"offset cap reported");near(limited.applied,32,"screen-relative cap",.01);
    p.ballisticMaxOffsetPercent=100;p.ballisticMaxTimeMs=100;
    limited=steady(100,16,8,240);check(limited.flags&BallisticLead::TimeLimit,"time cap reported");near(limited.applied,10,"time cap applies",.01);
    p.ballisticMaxTimeMs=750;BallisticLead lead;BallisticLead::Result r;int64_t stamp=1000000;
    auto step=[&](double velocity,double height=64,bool fresh=true){stamp+=10000;return lead.update({300,250,20,height},{velocity*.01,0},640,640,p,.01,stamp,fresh);};
    for(int k=0;k<150;++k)r=step(400);check(r.applied>60,"established forecast");
    const auto held=r;for(int k=0;k<50;++k){r=lead.update({300,250,20,64},{900,0},640,640,p,.01,stamp,true);near(r.applied,held.applied,"duplicate observation does not advance filters");}
    r=step(400,16);check(r.applied<held.applied*1.15,"isolated height outlier is not a distant target");
    for(int k=0;k<70;++k)r=step(0);check(std::abs(r.applied)<.1,"stop releases lead");
    for(int k=0;k<100;++k)r=step(-400);check(r.applied<-60,"reverse establishes correct sign");
    r=step(-400,64,false);near(r.applied,0,"stale input clears forecast");
    for(int k=0;k<100;++k)r=step(400);p.ballisticStrength=0;r=step(400);near(r.applied,0,"zero strength immediately disables");
    p.ballisticStrength=1;r=lead.update({300,250,20,64},{0,0},640,640,p,std::numeric_limits<double>::quiet_NaN(),stamp,true);near(r.applied,0,"bad timing clears forecast");
    p.kiX=5;p.kiY=4;p.kdX=3;p.kdY=2;RecoveredPid pid;pid.setConfig(p);
    near(pid.config().kiX+pid.config().kiY+pid.config().kdX+pid.config().kdY,0,"new mode forces I/D zero");
    p.algorithm=1;pid.setConfig(p);near(pid.config().kiX+pid.config().kiY+pid.config().kdX+pid.config().kdY,14,"old observed retains I/D");
    std::cout<<"PASS near/far/high-speed, independent caps, frame rates, stop/reverse, bad input and P+FF enforcement\n";
}

template<class A,class B>void equal(const A& a,const B& b){
    check(a.hasTarget==b.hasTarget&&a.targetId==b.targetId&&a.counts.x==b.counts.x&&a.counts.y==b.counts.y,"target/output parity");
#define V(field) near(a.field.x,b.field.x,#field " x");near(a.field.y,b.field.y,#field " y")
    V(anchor);V(controlAnchor);V(filteredCenter);V(trackedVelocity);V(error);V(followMotion);V(derivativeRaw);
#undef V
    near(a.leadApplied,b.leadApplied,"lead parity");near(a.leadRequested,b.leadRequested,"requested parity");
}
void oldParity(){
    for(int mode:{0,1,2})for(float amount:{0.f,1.f,5.f})for(bool world:{false,true}){
        control::ControllerConfig cfg;ballistic_reference::ControllerConfig refCfg;
        cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;refCfg.frameWidth=refCfg.frameHeight=refCfg.fovWidth=refCfg.fovHeight=640;
        cfg.buckets.byClassId={control::Bucket::Aim};refCfg.buckets.byClassId={ballistic_reference::Bucket::Aim};cfg.world.enabled=refCfg.world.enabled=world;
        control::RecoveredPidConfig p;ballistic_reference::RecoveredPidConfig rp;
        p.algorithm=rp.algorithm=mode;p.leadHalfBox=rp.leadHalfBox=amount;p.followX=rp.followX=.2f;
        p.feedforwardX=rp.feedforwardX=.025f;p.motionDelayMs=rp.motionDelayMs=23;
        control::RecoveredAimController c;ballistic_reference::RecoveredAimController reference;
        c.setConfig(cfg,p);reference.setConfig(refCfg,rp);control::ControllerIsolationProbe::owners(c);
        control::ControllerIsolationProbe::warmBallistic(c,cfg,p);
        for(int k=0;k<600;++k){
            control::ControlInput in;ballistic_reference::ControlInput ri;
            in.cross={320,320};ri.cross={320,320};in.dtSec=in.trackingDtSec=ri.dtSec=ri.trackingDtSec=.004+.001*std::sin(k*.2);
            in.observationTimeUs=ri.observationTimeUs=1000000+k*5000;in.nowUs=ri.nowUs=in.observationTimeUs+30000;
            in.frameIndex=ri.frameIndex=in.captureSequence=ri.captureSequence=k+1;
            in.detectionFresh=ri.detectionFresh=k%113>3;in.detectionFrameFresh=ri.detectionFrameFresh=k%97!=3;
            in.motionEventSum={std::sin(k*.13)*2,0};ri.motionEventSum={in.motionEventSum.x,0};in.pendingMotionPx={3,0};ri.pendingMotionPx={3,0};
            in.macro.predictionMs=ri.macro.predictionMs=12;
            if(in.detectionFresh){const double x=310+60*std::sin(k*.05);in.candidates={{{x,260,30,80},0,.99}};ri.candidates={{{x,260,30,80},0,.99}};}
            equal(c.update(in),reference.update(ri));
        }
    }
    std::cout<<"PASS 10800 exact prior-release controller steps for IDs 0/1/2 at lead 0/1/5, with inactive ballistic chain warmed\n";
}
void switching(){
    using namespace control;
    for(int from=0;from<4;++from)for(int to=0;to<4;++to)if(from!=to){
        ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;cfg.buckets.byClassId={Bucket::Aim};
        RecoveredPidConfig p;p.algorithm=from;p.leadHalfBox=1;RecoveredAimController live,fresh;live.setConfig(cfg,p);
        ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=.01;
        for(int k=0;k<100;++k){in.nowUs=in.observationTimeUs=1000000+k*10000;in.candidates={{{250.+k,280,20,60},0,.99}};live.update(in);}
        p.algorithm=to;live.setConfig(cfg,p);fresh.setConfig(cfg,p);
        for(int k=0;k<60;++k){in.nowUs=in.observationTimeUs=3000000+k*10000;in.candidates={{{200.+k,280,20,60},0,.99}};equal(live.update(in),fresh.update(in));}
    }
    runtime::PidRuntimeState state;std::set<const void*> windows,paths;state.addMovement({8,0,1010000,0});
    for(int mode=0;mode<4;++mode){state.selectAlgorithm(mode);windows.insert(&state.feedback());paths.insert(&state.path());
        near(state.feedback().sample(1000000,true,23).x,0,"feedback cursor independent");
        near(state.feedback().pendingCorrection(1000000,23,1,1).x,8,"in-flight successful facts retained");
        near(state.feedback().sample(1040000,true,23).x,8,"independent event consumption");}
    check(windows.size()==4&&paths.size()==4,"four feedback and path objects");
    std::cout<<"PASS all 12 algorithm switches and independent runtime feedback/path ownership\n";
}

void integrated(){
    using namespace control;
    ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;cfg.buckets.byClassId={Bucket::Aim};
    RecoveredPidConfig p;p.algorithm=3;p.ballisticMaxOffsetPercent=100;p.kiX=p.kdX=10;p.leadHalfBox=0;
    RecoveredAimController c,macro;c.setConfig(cfg,p);macro.setConfig(cfg,p);
    ControlOutput out;
    for(int k=0;k<180;++k){ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=.01;
        in.nowUs=in.observationTimeUs=1000000+k*10000;in.candidates={{{316,300,8,16},0,.99}};
        in.motionEventSum={1/p.motionPixelsPerCountX,0};out=c.update(in);in.macro.predictionMs=500;auto other=macro.update(in);
        near(out.leadApplied,other.leadApplied,"horizontal macro forecast not added twice");
        near(out.controlAnchor.x,other.controlAnchor.x,"macro X prediction replaced only in new mode");
    }
    check(out.hasTarget&&out.leadApplied>70&&out.leadLimit==640,"full controller exceeds even old five-half-width cap with world disabled");
    check(out.ballisticPredictionMs==750&&(out.ballisticFlags&1),"full controller publishes time limit");
    p.maskX=true;c.setConfig(cfg,p);ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=.01;
    in.nowUs=in.observationTimeUs=4000000;in.candidates={{{316,300,8,16},0,.99}};out=c.update(in);
    near(out.leadApplied,0,"masked X releases new lead");check(out.counts.x==0,"masked X cannot output");
    std::cout<<"PASS complete ballistic controller: world disabled, old lead zero, cap telemetry, macro accounting and masked output\n";
}

void persistenceAndUi(QApplication& app,const char* preview){
    QTemporaryDir temp;check(temp.isValid(),"temporary fixtures");Config source;source.hotkeys.resize(1);auto& h=source.hotkeys[0];
    for(int b=0;b<3;++b){auto& saved=h.pid_parameters[b];saved.seed(hotkey_pid::active(h,b));
        for(int m=0;m<4;++m){auto& p=saved.algorithms[m];p.kpX=.5f+b*.25f+m*.125f;p.ballisticStrength=.5f+b*.5f;p.ballisticMaxTimeMs=300+100*b;p.ballisticMaxOffsetPercent=20+10*b;}
        hotkey_pid::active(h,b)=saved.algorithms[3];}
    auto verify=[&](const HotkeyProfile& v){for(int b=0;b<3;++b){auto a=hotkey_pid::snapshot(h,b),r=hotkey_pid::snapshot(v,b);
        check(hotkey_pid::active(v,b).algorithm==3,"active new algorithm persists");
        for(int m=0;m<4;++m){near(a.algorithms[m].kpX,r.algorithms[m].kpX,"all twelve parameter banks persist");
            near(a.algorithms[m].ballisticStrength,r.algorithms[m].ballisticStrength,"strength persists");}
        near(hotkey_pid::active(v,b).ballisticMaxTimeMs,300+100*b,"active horizon persists");
        near(hotkey_pid::active(v,b).ballisticMaxOffsetPercent,20+10*b,"active frame bound persists");}};
    const auto ini=temp.filePath("new.ini"),json=temp.filePath("new.json");QString error;
    check(source.saveConfig(ini.toStdString()),"INI save");Config loaded;check(loaded.loadConfig(ini.toStdString()),"INI reopen");verify(loaded.hotkeys[0]);
    check(aim_controller_file::save(json,h,error),"JSON v4 save");HotkeyProfile imported;check(aim_controller_file::load(json,imported,error),"JSON v4 load");verify(imported);
    QJsonObject doc;{QFile f(json);check(f.open(QIODevice::ReadOnly),"read JSON");doc=QJsonDocument::fromJson(f.readAll()).object();}
    const auto write=[&](){QFile f(json);check(f.open(QIODevice::WriteOnly),"write JSON fixture");f.write(QJsonDocument(doc).toJson());};
    auto v4=doc;doc.insert("version",3);auto all=doc["algorithm_parameters"].toObject();
    for(const auto* name:{"default","secondary","scope"}){auto bank=all[name].toObject();bank.remove("3");all[name]=bank;doc[name]=bank["0"];}
    doc["algorithm_parameters"]=all;write();check(aim_controller_file::load(json,imported,error),"v3 migration");
    for(int b=0;b<3;++b){near(hotkey_pid::active(imported,b).kpX,h.pid_parameters[b].algorithms[2].kpX,"saved test promoted to classic");
        near(imported.pid_parameters[b].algorithms[0].kpX,h.pid_parameters[b].algorithms[0].kpX,"old classic values archived without overwrite");
        near(imported.pid_parameters[b].algorithms[3].kpX,h.pid_parameters[b].algorithms[1].kpX,"new mode seeded from observed values");
        near(imported.pid_parameters[b].algorithms[3].kiX+imported.pid_parameters[b].algorithms[3].kdX,0,"migrated ballistic I/D zero");}
    doc=v4;auto broken=doc["scope"].toObject();broken["ballistic_max_time_ms"]=2001;doc["scope"]=broken;write();
    imported=h;check(!aim_controller_file::load(json,imported,error),"invalid forecast rejected");verify(imported);
    {QFile f(ini);check(f.open(QIODevice::WriteOnly),"legacy INI fixture");f.write("[hotkey.0]\nname=legacy\nrecovered_pid_algorithm=0\nrecovered_pid_kp_x=0.3\npid_parameters.0.2.present=true\npid_parameters.0.2.kp_x=0.8\n");}
    check(loaded.loadConfig(ini.toStdString()),"legacy INI load");check(loaded.hotkeys[0].recovered_pid.algorithm==2,"classic test promoted");
    near(loaded.hotkeys[0].recovered_pid.kpX,.8,"saved test parameters retained",1e-6);near(loaded.hotkeys[0].pid_parameters[0].algorithms[0].kpX,.3,"legacy values retained",1e-6);
    QWidget panel;auto* layout=new QVBoxLayout(&panel);auto* selector=createPidAlgorithmSelector("test",&panel);layout->addWidget(selector);
    check(selector->currentData().toInt()==2&&selector->count()==4,"classic test is primary, legacy is compatible");selector->setCurrentIndex(selector->findData(3));
    auto* controls=createBallisticControls("test",&panel);layout->addWidget(controls);
    check(controls->findChild<QDoubleSpinBox*>("testBallisticMaxTime")->maximum()==2000,"time control range");
    controls->findChild<QDoubleSpinBox*>("testBallisticStrength")->setValue(2.3);near(controls->findChild<QDoubleSpinBox*>("testBallisticStrength")->value(),2.3,"editable universal strength");
    const auto status=ballisticStatusText(750,500,320,320,3);check(status.contains(QStringLiteral("预测时间触顶"))&&status.contains(QStringLiteral("偏移触顶")),"limits visible");
    auto* label=new QLabel(status);label->setWordWrap(true);layout->addWidget(label);panel.resize(720,620);panel.show();app.processEvents();
    if(preview){QImage image(panel.size(),QImage::Format_ARGB32);image.fill(Qt::white);panel.render(&image);check(image.save(QString::fromLocal8Bit(preview)),"render controls");}
    std::cout<<"PASS INI/JSON v4, v3/legacy promotion, archived values, twelve independent banks and Qt controls\n";
}
int main(int argc,char** argv){QApplication app(argc,argv);try{
    const int font=QFontDatabase::addApplicationFont(QString::fromLocal8Bit(qgetenv("WINDIR"))+"/Fonts/msyh.ttc");
    const auto names=QFontDatabase::applicationFontFamilies(font);if(!names.isEmpty())app.setFont(QFont(names.front(),10));
    forecast();smoothing(argc>2?argv[2]:nullptr);smoothingController();ballisticXY();ballisticAxes();oldParity();switching();integrated();persistenceAndUi(app,argc>1?argv[1]:nullptr);
    std::cout<<"PASS ballistic: "<<checks<<" checks\n";return 0;
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
