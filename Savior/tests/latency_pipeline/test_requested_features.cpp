#include "config/config.h"
#include "mouse/role_driver.h"
#include "control/recovered_aim_controller.h"
#include "crosshair/max_deviation.h"
#include "keyboard/hotkey_selection.h"
#include "mouse/trigger_target.h"
#include "mouse/trigger_scope.h"
#include "widgets/AimControllerFile.h"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QFile>
#include <cmath>
#include <iostream>
#include <cstdlib>

int checks=0;
void check(bool ok,const char* message){++checks;if(!ok){std::cerr<<"FAIL "<<message<<'\n';std::exit(1);}}
void near(double a,double b,const char* message){check(std::isfinite(a)&&std::abs(a-b)<1e-5,message);}

void hotkeys(){
    HotkeyProfile right,side,both,always;
    right.keys={"RightMouseButton"};side.keys={"X1MouseButton"};both.keys={"RightMouseButton","X1MouseButton"};both.keys_chord=true;
    always.keys={"None"};std::vector<HotkeyProfile> profiles{always,right,side,both};
    bool r=false,s=false;
    auto pressed=[&](const auto& keys){for(const auto& key:keys)if(key=="None"||(key=="RightMouseButton"&&r)||(key=="X1MouseButton"&&s))return true;return false;};
    check(selectActiveHotkeyIndex(profiles,u8"默认",pressed)==0,"always-active fallback");
    r=true;check(selectActiveHotkeyIndex(profiles,u8"默认",pressed)==1,"right-only parameters");
    s=true;check(selectActiveHotkeyIndex(profiles,u8"默认",pressed)==3,"chord outranks earlier single-key profiles");
    r=false;check(selectActiveHotkeyIndex(profiles,u8"默认",pressed)==2,"side-only parameters after chord release");
    profiles[3].trigger_enabled=true;r=true;
    check(profiles[selectActiveHotkeyIndex(profiles,u8"默认",pressed)].trigger_enabled,"chord selects its own trigger parameters");
    profiles[1].enable_toggle_key="F8";HotkeyToggleSampler sampler;bool down=false;
    auto toggle=[&](const auto& key){return key=="F8"&&down;};
    check(!sampler.sample(profiles,u8"默认",toggle),"toggle seeds current state");down=true;
    check(!sampler.sample(profiles,u8"默认",toggle)&&profiles[1].enabled&&profiles[2].enabled,"selecting an already enabled profile never disables it");
    check(!sampler.sample(profiles,u8"默认",toggle),"held selector does not repeat");down=false;profiles[1].enabled=false;sampler.sample(profiles,u8"默认",toggle);down=true;
    check(sampler.sample(profiles,u8"默认",toggle)&&profiles[1].enabled,"disabled profile can be selected by its key");
}
void exclusiveToggles(){
    std::vector<HotkeyProfile> p(4);p[0].name="rifle";p[1].name="sniper";p[2].name="hip";p[3].name="other";p[3].group="other";
    p[0].enable_toggle_key="Key1";p[1].enable_toggle_key="Key2";p[3].enable_toggle_key="Key1";
    HotkeyToggleSampler sampler;std::string down;auto pressed=[&](const auto& key){return key==down;};
    check(sampler.sample(p,u8"默认",pressed)&&p[0].enabled&&!p[1].enabled,"saved multiple toggles normalise to one");
    check(p[2].enabled&&p[3].enabled,"unbound and other config groups are untouched");
    down="Key2";check(sampler.sample(p,u8"默认",pressed)&&!p[0].enabled&&p[1].enabled&&p[2].enabled,"sniper selection disables rifle only");
    check(!sampler.sample(p,u8"默认",pressed),"held selector does not alternate");
    down="";sampler.sample(p,u8"默认",pressed);down="Key1";
    check(sampler.sample(p,u8"默认",pressed)&&p[0].enabled&&!p[1].enabled,"rifle selection disables sniper");
    down="";sampler.sample(p,u8"默认",pressed);down="Key1";
    check(!sampler.sample(p,u8"默认",pressed)&&p[0].enabled&&!p[1].enabled&&p[2].enabled,"second press keeps selected group enabled and unbound group unchanged");
    p[0].keys=p[1].keys={"RightMouseButton"};p[2].keys={"X1MouseButton"};
    HotkeyProfile unboundOff;unboundOff.name="unbound-off";unboundOff.enable_toggle_key="None";unboundOff.enabled=false;p.push_back(unboundOff);
    down="";sampler.sample(p,u8"默认",pressed);
    for(int selected:{0,0,1,1,0,0,1,1,1,0}){
        down=selected==0?"Key1":"Key2";const bool was=p[selected].enabled;
        check(sampler.sample(p,u8"默认",pressed)==!was,"repeated selected key produces no state change");
        check(p[selected].enabled&&!p[1-selected].enabled,"1/1/2/2 sequence keeps exactly the requested selector profile");
        check(p[2].enabled&&p[3].enabled&&!p[4].enabled,"unbound enabled/disabled profiles and other config groups remain unchanged");
        const auto right=[](const auto& keys){return std::find(keys.begin(),keys.end(),"RightMouseButton")!=keys.end();};
        const auto side=[](const auto& keys){return std::find(keys.begin(),keys.end(),"X1MouseButton")!=keys.end();};
        check(selectActiveHotkeyIndex(p,u8"默认",right)==selected,"real aim binding resolves to the selected rifle/sniper profile");
        check(selectActiveHotkeyIndex(p,u8"默认",side)==2,"unbound hip profile remains independently usable");
        check(!sampler.sample(p,u8"默认",pressed),"holding selected key has no additional effect");
        down="";check(!sampler.sample(p,u8"默认",pressed),"release does not disable selection");
    }
}
void emptyOffProfile(){
    std::vector<HotkeyProfile> p(3);
    for(int i=0;i<3;++i){p[i].name=i==0?"rifle":i==1?"sniper":"off";p[i].keys={"RightMouseButton"};p[i].enable_toggle_key="Key"+std::to_string(i+1);p[i].enabled=i==0;p[i].ctl_enabled=i<2;}
    HotkeyToggleSampler sampler;std::string down;auto pressed=[&](const auto& key){return key==down;};
    const auto aim=[](const auto& keys){return std::find(keys.begin(),keys.end(),"RightMouseButton")!=keys.end();};
    check(!sampler.sample(p,u8"默认",pressed),"off-profile selector initialises without changing saved selection");
    for(int selected:{2,2,0,0,1,1,2,2}){
        down=p[selected].enable_toggle_key;sampler.sample(p,u8"默认",pressed);
        check(p[selected].enabled&&!p[(selected+1)%3].enabled&&!p[(selected+2)%3].enabled,"blank off profile competes with rifle and sniper selectors");
        const int active=selectActiveHotkeyIndex(p,u8"默认",aim);check(active==selected,"aim binding selects blank off profile without falling back to rifle/sniper");
        if(selected==2)check(!p[active].ctl_enabled&&!triggerParamsOf(p[active]).trigger_enabled,"blank profile has neither aim control nor automatic trigger enabled");
        else check(p[active].ctl_enabled,"1 and 2 restore their configured aim controller");
        down="";sampler.sample(p,u8"默认",pressed);
    }
    QTemporaryDir temp;Config saved;saved.hotkeys=p;const auto file=temp.filePath("off-profile.ini").toStdString();
    check(saved.saveConfig(file),"save empty off profile");Config loaded;check(loaded.loadConfig(file),"reload empty off profile");
    check(loaded.hotkeys.size()==3&&loaded.hotkeys[2].enabled&&!loaded.hotkeys[0].enabled&&!loaded.hotkeys[1].enabled&&!loaded.hotkeys[2].ctl_enabled&&!loaded.hotkeys[2].trigger_enabled,"off profile selection and disabled actions survive INI");
}
void scopeAndDeviation(){
    boss::TriggerTargetSelector selector;std::vector<control::Candidate> boxes{{{350,285,30,70},0,.99}};
    const auto target=selector.select(boxes,{{0,.5f,.5f,100,100}},{320,320},200,200,.2,true);
    check(target.valid&&!target.contains({320,320}),"target visible before crosshair reaches trigger zone");
    boss::ScopeController early(true),old(true);
    check(early.tick(target.valid,true,boss::scopeMode(4),0,1000).press_right,"new scope mode opens on detection");
    check(!old.tick(false,true,boss::scopeMode(2),0,1000).press_right,"existing scope mode retains hit-zone trigger");
    check(!early.tick(false,true,4,0,1010).release_right,"detection scope remains held during activation");
    check(early.forceRelease().release_right,"activation end releases detection scope");
    check(boss::scopeMode(3)==0&&boss::scopeMode(4)==4,"legacy removed scope ID is not repurposed");
    check(crosshair::withinMaxDeviation(384,240,640,480,10,1),"horizontal deviation boundary uses frame width");
    check(!crosshair::withinMaxDeviation(385,240,640,480,10,1),"reject horizontal excess");
    check(!crosshair::withinMaxDeviation(320,245,640,480,10,1),"vertical deviation uses frame height");
    check(crosshair::withinMaxDeviation(320,240,640,480,0,0),"zero deviation accepts exact center");
    check(!crosshair::withinMaxDeviation(320.1,240,640,480,0,0),"zero deviation rejects off-center result");
}
void distanceAndWeakening(){
    control::WorldSettings w;w.enabled=w.distanceAimEnabled=true;
    w.nearAimX[0]=.25;w.nearAimY[0]=1.2;w.farAimX[0]=.75;w.farAimY[0]=.8;
    control::WorldTarget t;t.observed=true;t.rangeState=0;t.rangeUs=100;t.rangeMeters=10;
    const auto nearPoint=control::distanceAimPoint(w,0,t,100);check(bool(nearPoint),"valid same-frame distance");
    near(nearPoint->x,.25,"near X");near(nearPoint->y,1.2,"near Y exceeds frame top ratio");
    t.rangeMeters=40;const auto farPoint=control::distanceAimPoint(w,0,t,100);
    near(farPoint->x,.75,"far X");near(farPoint->y,.8,"far Y");
    check(!control::distanceAimPoint(w,0,t,101),"stale distance cannot change aim point");
    control::AimPointConfig anchor;anchor.yOffset=anchor.yOffsetMax=1.2;
    near(control::computeAnchor({320,320},{300,280,40,80},anchor,1).y,264,"fixed aim above box top");
    for(int mode:{0,1,2}){
        control::ControllerConfig c;c.frameWidth=c.frameHeight=c.fovWidth=c.fovHeight=640;c.buckets.byClassId={control::Bucket::Aim};
        c.yWeakeningEnabled=true;c.yWeakeningReturnStrength=.25;
        control::RecoveredPidConfig p;p.algorithm=mode;p.kpX=0;p.kpY=1;p.kiX=p.kiY=p.kdX=p.kdY=0;
        p.feedforwardY=.1f;p.deadzoneX=p.deadzoneY=0;p.motionPixelsPerCountY=.345f;
        control::RecoveredAimController ctl;ctl.setConfig(c,p);
        control::ControlInput in;in.firing=true;in.dtSec=in.trackingDtSec=1./240;in.candidates={{{300,280,40,80},0,.99}};
        for(double y:{320.,300.,280.}){in.cross={320,y};const auto r=ctl.update(in);check(r.engaged&&r.counts.y==0,"firing allows crosshair to rise inside box without restoring waist");}
        in.cross={320,275};check(ctl.update(in).counts.y>=0,"no automatic upward correction beyond box top");
        in.cross={320,370};const auto below=ctl.update(in);check(below.counts.y<=0&&std::abs(below.counts.y)<=2,"below-box return is weakened");
        in.cross={320,300};in.firing=false;check(ctl.update(in).counts.y>0,"normal Y aiming resumes after firing");
    }
}
void distanceClassIntegration(){
    for(int mode:{0,1,2})for(int bank:{0,1,2})for(double range:{10.,30.})for(bool permission:{false,true}){
        control::ControllerConfig c;c.frameWidth=c.frameHeight=c.fovWidth=c.fovHeight=640;c.buckets.byClassId={control::Bucket::Aim};
        c.world.enabled=c.world.distanceAimEnabled=true;c.world.nearAimY={.8,.7,.6};c.world.farAimY={.3,.2,.1};
        c.worldBank=bank;c.worldContext="class-distance";if(!permission)c.world.distanceAimDisabledClasses={0};
        control::RecoveredPidConfig pid;pid.algorithm=mode;control::RecoveredAimController ctl;ctl.setConfig(c,pid);
        control::ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=.01;in.nowUs=in.observationTimeUs=1000000;in.captureSequence=in.frameIndex=1;
        const control::Box box{300,200,40,200};in.candidates={{box,0,.95}};auto world=std::make_shared<control::WorldView>();
        world->context=c.worldContext;world->bank=bank;world->sequence=1;world->capturedUs=1000000;
        control::WorldTarget target;target.id=42;target.classId=0;target.box=box;target.confidence=.95;target.observed=true;
        target.rangeState=0;target.rangeUs=1000000;target.rangeMeters=range;target.parts={{0,box}};world->targets={target};in.worldObservation=world;
        const auto out=ctl.update(in);check(out.hasTarget,"distance class target acquired");
        const double y=permission?(range<=20?c.world.nearAimY[bank]:c.world.farAimY[bank]):.5;
        check(std::abs(out.anchor.y-(400-y*200))<=1,"class switch gates distance point in every PID/bank/segment");
    }
}
void classWeakening(){
    for(int mode:{0,1,2})for(double top:{0.,25.,50.,100.})for(bool permission:{false,true}){
        control::ControllerConfig c;c.frameWidth=c.frameHeight=c.fovWidth=c.fovHeight=640;c.buckets.byClassId={control::Bucket::Aim};
        c.yWeakeningEnabled=true;c.yWeakeningTopPercent=top;control::ClassAimPoint cls;cls.classId=0;cls.yWeakeningEnabled=permission;c.classAimPoints={cls};
        control::RecoveredPidConfig p;p.algorithm=mode;p.kpY=1;p.kiY=p.kdY=p.feedforwardY=0;p.deadzoneY=0;
        control::RecoveredAimController ctl;ctl.setConfig(c,p);control::ControlInput in;in.firing=true;in.dtSec=in.trackingDtSec=1./240;
        in.candidates={{{300,280,40,80},0,.99}};const double boundary=360-80*top/100.;
        in.cross={320,boundary};auto out=ctl.update(in);check(out.engaged,"class weakening target engaged");
        near(out.anchor.y,permission?boundary:320.,"selected class permission and percentage determine Y hold boundary");
        if(permission){in.cross={320,boundary-5};out=ctl.update(in);near(out.anchor.y,boundary,"crosshair beyond percentage boundary is restored to boundary");}
    }
}
void persistence(){
    QTemporaryDir temp;Config source;source.hotkeys.resize(1);auto& h=source.hotkeys[0];
    h.enable_toggle_key="F8";h.ctl_y_offset=h.ctl_y_offset_max=1.25;
    h.y_weakening_enabled=true;h.y_weakening_return_strength=.18;h.y_weakening_top_percent=72.5;h.head_body_fusion_enabled=false;
    h.aim_classes={{0},{1}};h.aim_classes[0].y_weakening_enabled=false;source.world.distanceAimDisabledClasses={1,3};
    h.crosshair_profile_configured=true;h.crosshair.crosshair_max_deviation_x_percent=8;h.crosshair.crosshair_max_deviation_y_percent=12;
    h.trigger_auto_scope=4;source.world.nearAimX[0]=.2;source.world.farAimX[0]=.8;source.world.nearAimY[0]=1.25;
    for(int bank=0;bank<3;++bank)for(int mode=0;mode<3;++mode){
        auto selected=hotkey_pid::active(h,bank);selected.algorithm=mode;hotkey_pid::assign(h,bank,selected);
        auto edited=hotkey_pid::active(h,bank);edited.kpX=float(1+bank+mode*.1);hotkey_pid::assign(h,bank,edited);
    }
    const auto ini=temp.filePath("features.ini");check(source.saveConfig(ini.toStdString()),"save feature INI");
    Config loaded;check(loaded.loadConfig(ini.toStdString()),"load feature INI");
    const auto& r=loaded.hotkeys[0];check(r.enable_toggle_key=="F8"&&r.y_weakening_enabled,"toggle and weakening saved");
    check(!r.head_body_fusion_enabled&&r.y_weakening_top_percent==72.5&&!r.aim_classes[0].y_weakening_enabled&&r.aim_classes[1].y_weakening_enabled,"per-hotkey fusion and class weakening persist");
    check(!loaded.world.distanceAimForClass(1)&&loaded.world.distanceAimForClass(0)&&!loaded.world.distanceAimForClass(3),"distance class permissions persist");
    near(r.ctl_y_offset,1.25,"Y range survives INI");near(r.crosshair.crosshair_max_deviation_x_percent,8,"X deviation saved");
    near(loaded.world.nearAimX[0],.2,"near distance X saved");check(r.trigger_auto_scope==4,"new scope mode saved");
    for(int bank=0;bank<3;++bank)for(int mode=0;mode<3;++mode)near(hotkey_pid::snapshot(r,bank).algorithms[mode].kpX,1+bank+mode*.1,"all nine PID parameter sets survive INI");
    QString error;const auto path=temp.filePath("controller.json");check(aim_controller_file::save(path,h,error),"save parameter JSON");
    HotkeyProfile restored;check(aim_controller_file::load(path,restored,error),"load parameter JSON");
    for(int bank=0;bank<3;++bank)for(int mode=0;mode<3;++mode)near(hotkey_pid::snapshot(restored,bank).algorithms[mode].kpX,1+bank+mode*.1,"all nine PID parameter sets survive JSON");
}
struct FakeDriver:mouse_driver::IDriver {
    int moves=0,buttons=0,keys=0,masks=0;bool connected=true;
    const char* name()const override{return "FAKE";}uint32_t capabilities()const override{return 511;}
    bool isOpen()const override{return connected;}std::string lastError()const override{return {};}
    bool move(int,int)override{++moves;return true;}bool leftDown()override{++buttons;return true;}bool leftUp()override{++buttons;return true;}
    bool rightDown()override{++buttons;return true;}bool rightUp()override{++buttons;return true;}bool middleDown()override{return true;}bool middleUp()override{return true;}
    bool keyDown(int)override{++keys;return true;}bool keyUp(int)override{++keys;return true;}bool tapKey(int,int,int)override{++keys;return true;}
    bool maskRealKeyboard(int)override{++masks;return true;}bool maskPhysicalKey(int,bool)override{++masks;return true;}
    int physicalKeyPressed(int)const override{return 1;}int physicalButtonPressed(int)const override{return 0;}
};
void roles(){
    auto mouse=std::make_shared<FakeDriver>(),keyboard=std::make_shared<FakeDriver>();mouse_driver::RoleDriver split(mouse,keyboard);
    check(split.move(3,4)&&split.leftDown(),"mouse commands routed");check(mouse->moves==1&&mouse->buttons==1&&!keyboard->moves&&!keyboard->buttons,"secondary never receives mouse output");
    check(split.tapKey(4,50,0)&&split.keyDown(5)&&split.keyUp(5)&&split.maskRealKeyboard(50)&&split.maskPhysicalKey(5,true),"keyboard commands routed");
    check(keyboard->keys==3&&keyboard->masks==2&&!mouse->keys&&!mouse->masks,"keyboard state and masking remain on secondary");
    check(split.physicalKeyPressed(5)==1&&split.physicalButtonPressed(1)==0,"raw inputs read from correct endpoints");
    keyboard->connected=false;check(split.move(1,2)&&!split.keyDown(4)&&!mouse->keys,"keyboard disconnect never reroutes onto mouse");
    mouse_driver::RoleDriver missing(mouse,{});check(missing.isOpen()&&!missing.tapKey(4,10,0),"missing secondary leaves mouse available");
    Config c;c.secondary_box.enabled=true;c.secondary_box.method="JANUS";c.secondary_box.janus_ip="192.168.7.3";c.secondary_box.janus_gamepad_config="secondary-specific";
    QTemporaryDir dir;const auto path=(dir.path()+"/boxes.ini").toStdString();check(c.saveConfig(path),"dual role INI save");Config restored;check(restored.loadConfig(path),"dual role INI load");
    check(restored.secondary_box.enabled&&restored.secondary_box.janus_ip=="192.168.7.3"&&restored.janus_ip=="192.168.7.2"&&restored.secondary_box.janus_gamepad_config=="secondary-specific","all Janus roles and gamepad settings independent in INI");
}
int main(int argc,char** argv){QCoreApplication app(argc,argv);hotkeys();exclusiveToggles();emptyOffProfile();scopeAndDeviation();distanceAndWeakening();distanceClassIntegration();classWeakening();persistence();roles();std::cout<<"PASS requested aim features: "<<checks<<" checks\n";}
