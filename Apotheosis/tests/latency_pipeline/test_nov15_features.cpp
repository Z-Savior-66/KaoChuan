#define main archived_prediction_main
#include "test_observed_prediction.cpp"
#undef main
#include "control/optic_scope_state.h"
#include "control/target_switch_delay.h"
#include "mouse/am_trigger.h"
#include "mouse/trigger_target.h"
#include "widgets/MacroShareCode.h"
#include "widgets/HoverHelp.h"
#include "widgets/FormKit.h"
#include "widgets/AimOffsetEditor.h"
#include "runtime/aim_loop.h"
#include "runtime/aimpoint_recoil.h"
#include "pages/AimSettingsPage.h"
#include "pages/AimpointRecoilPage.h"
#include "widgets/UpdateNotice.h"
#include <QTabWidget>
#include <QListWidget>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QLineEdit>
#include "pages/AutoCapturePage.h"
#include "pages/AutoFlashPage.h"
#include "pages/StatsPage.h"
#include "widgets/TriggerWorkflowEditor.h"
#include "widgets/MacroConditionList.h"
#include "macro/profile_conditions.h"
#include "capture/auto_capture.h"
#include "runtime/latency_probe.h"
#include "runtime/optic_recognition.h"
#include "capture/raw_nv12_frame.h"
#include "mem/gpu_image.h"
#include "ballistic-trial/reference/recovered_aim_controller.h"
#include <opencv2/imgcodecs.hpp>
#include <QToolButton>
#include <thread>
#include "model_crypto/protected_engine_cache.h"
#include "../../client/modeltool/settings_store.h"
#include <QCheckBox>
#include <QToolTip>
#include <QVBoxLayout>
#include <limits>
#ifdef near
#error Windows near macro must not suppress numerical assertions
#endif
// UI publication and device status boundaries are test substitutes; controls,
// config serialization, PID computation and recognition worker remain real.
void ConfigBridge::flush(){}
namespace runtime_config {
std::shared_ptr<const Config> read() {
    static int revision = -1;
    static std::shared_ptr<const Config> snapshot;
    if (revision != publications) { snapshot = std::make_shared<Config>(config); revision = publications; }
    return snapshot;
}
}
namespace hotkey_blocking {std::string status(){return "fixture";}std::string axisStatus(){return "fixture";}}
namespace runtime {std::atomic<int> g_active_hotkey_index{-1};}
std::atomic<bool> shouldExit{false};std::atomic<unsigned> fixtureButtons{0};
bool isAnyKeyPressed(const std::vector<std::string>& keys){for(const auto& key:keys){const int bit=key=="LeftMouseButton"?1:key=="RightMouseButton"?2:0;if(bit&&(fixtureButtons.load()&bit))return true;}return false;}
bool isAllKeysPressed(const std::vector<std::string>& keys){if(keys.empty())return false;const auto bits=fixtureButtons.load();for(const auto& key:keys){const int bit=key=="LeftMouseButton"?1:key=="RightMouseButton"?2:0;if(!bit||!(bits&bit))return false;}return true;}
void pump(int ms){QEventLoop loop;QTimer::singleShot(ms,&loop,&QEventLoop::quit);loop.exec();}
void opticState(){
    using namespace control;
    OpticScopeState state;
    state.setAds(true,900000);
    state.observe(OpticKind::Variable24,1000000);state.observe(OpticKind::Variable24,1020000);
    check(!state.selection().confirmed,"two frames insufficient");
    state.observe(OpticKind::Variable24,1040000);
    check(state.selection().confirmed&&state.selection().scope==1,"variable24 defaults low");
    state.keys(true,false,false,1040000);
    check(!state.selection().high,"disabled listener cannot toggle");
    state.keys(false,false,true,1040000);
    state.keys(true,false,true,1040000);
    check(state.selection().scope==3,"one edge selects4x");
    state.keys(true,false,true,1100000);
    check(state.selection().scope==3,"held key preserves mode");

    state.observe(OpticKind::Unknown,1200000);
    state.observe(OpticKind::Unknown,2400000);
    check(state.selection().confirmed&&state.selection().scope==3,"unknown and a long frame gap preserve confirmation");
    for (int i=0;i<140;++i) state.observe(OpticKind::Unknown,2400100+i*600);
    check(state.selection().confirmed&&state.selection().scope==3,"extended empty recognition streak keeps the remembered optic");
    state.setAds(false,2500000);
    for(int i=0;i<3;++i)state.observe(OpticKind::Classic1,2600000+i*50000);
    state.setAds(true,3000000);
    check(state.selection().scope==3,"hipfire frames and reopening preserve 4x");

    const OpticZoomHint two{2,202,-15,25,18};
    const OpticZoomHint four{4,203,-14,25,18};
    state.observeHint(two,3000000);
    state.observeHint(two,3040000);
    state.observeHint(two,3080000);
    check(state.selection().scope==3,"ADS transition cannot sync the readout");
    state.observeHint(two,3120000);
    state.observeHint({2,217,-14,31,24},3170000);
    state.observeHint(two,3220000);
    state.observeHint(two,3220000);
    check(state.selection().scope==3,"motion and duplicate captures cannot complete readout confirmation");
    state.observeHint(two,3270000);
    state.observeHint(two,3320000);
    check(state.selection().scope==1&&state.selection().readoutSynced,"new stable 2x readout corrects remembered 4x");

    state.keys(false,false,true,3330000);
    state.keys(true,false,true,3340000);
    state.observeHint(two,3350000);state.observeHint(two,3400000);state.observeHint(two,3450000);
    check(state.selection().scope==3&&!state.selection().readoutSynced,"manual change clears readout evidence");
    state.setAds(false,3460000);
    state.keys(false,true,true,3460000);
    check(state.selection().scope==1,"reset works while closed");
    state.setAds(true,3700000);
    for(int i=0;i<3;++i)state.observeHint(four,3830000+i*50000);
    check(state.selection().scope==3&&state.selection().readoutSynced,"new stable 4x synchronizes without a key");
    state.observe(OpticKind::Bruiser2,4000000);state.observe(OpticKind::Bruiser2,4050000);
    check(state.selection().scope==3,"suspected change preserves confirmed scope");
    state.observe(OpticKind::Bruiser2,4100000);
    check(state.selection().scope==1&&state.selection().kind==OpticKind::Bruiser2,"confirmed new family selects fixed 2x");
    for(int i=0;i<3;++i)state.observe(OpticKind::Variable24,4150000+i*50000);
    check(state.selection().scope==1&&!state.selection().readoutSynced,"different optic clears prior variable position");
    for(const auto kind:{OpticKind::Sniper6,OpticKind::Variable48,OpticKind::AmbiguousSniper}){
        state.reset();state.setAds(true,4900000);
        for(int i=0;i<3;++i)state.observe(kind,5000000+i*20000);
        check(!state.selection().confirmed&&state.selection().kind==kind,"identified unsupported scope pauses prediction");
    }
}
void switches(){
    control::TargetSwitchDelay d;check(d.ready(1,1000000,100),"initial target immediate");
    check(!d.ready(2,1010000,100),"real target switch waits");check(!d.ready(2,1109999,100),"delay boundary");check(d.ready(2,1110000,100),"stable candidate reaches delay");
    check(d.ready(2,1120000,100),"same target does not wait");check(!d.ready(3,1130000,100),"next target waits");d.miss();check(!d.ready(3,1250000,100),"miss restarts candidate evidence");
    check(!d.ready(4,1260000,100),"new candidate restarts delay");check(d.ready(4,1260000,0),"zero preserves immediate behavior");
    d.reset();check(d.ready(8,1300000,5000),"release/reset restores first-acquisition semantics");
}
void triggerRegion(){
    boss::TriggerTargetSelector selector;std::vector<control::Candidate> candidates{{{100,100,20,40},0,.99}};
    TriggerAimClass rule;rule.class_id=0;rule.x_offset=rule.y_offset=.5;rule.range_x_percent=rule.range_y_percent=50;
    auto raw=selector.select(candidates,{rule},{150,140},640,640,.1,true);check(!raw.contains({150,140}),"raw target excludes future point");
    boss::TriggerPredictionRegion forecast{true,false,0,candidates[0].box,{40,20}};
    auto future=selector.select(candidates,{rule},{150,140},640,640,.1,true,boss::TriggerPriority::Strict,forecast);
    check(future.contains({150,140}),"predicted region actually authorizes future point");check(!future.contains({110,120}),"old raw point no longer authorizes shot");
    check(raw.trackId==future.trackId,"lead does not change raw target identity");near(future.halfWidth,raw.halfWidth,"prediction preserves range width");
    forecast.classId=1;auto other=selector.select(candidates,{rule},{150,140},640,640,.1,true,boss::TriggerPriority::Strict,forecast);check(!other.contains({150,140}),"another class never borrows forecast");
    check(!selector.select(candidates,{rule},{150,140},640,640,.1,false,boss::TriggerPriority::Strict,forecast).valid,"old image never fires");
}
void sharesAndConditions(){
    macros::Program p;p.id="share-test";p.name="test";p.enabled=true;p.options["concurrency_version"]="2";macros::Action a;a.type=macros::ActionType::Delay;a.a=a.b=10;p.actions.push_back(a);macros::normalize(p);
    const auto code=macro_share::encode({p});std::vector<macros::Program> loaded;QString error;
    check(macro_share::decode(code,loaded,error)&&loaded.size()==1&&loaded[0]==p,"share-code exact roundtrip");
    auto damaged=code;damaged[10]=damaged[10]=='A'?'B':'A';const auto before=loaded;
    check(!macro_share::decode(damaged,loaded,error)&&loaded==before,"corruption atomically rejected");
    check(!macro_share::decode(QString(3*1024*1024+1,'A'),loaded,error),"share limit enforced");
    macros::RuleSnapshot snapshot;snapshot.values["profile.name"]=macros::Value::string("Apex");snapshot.values["hotkey.enabled:Default/Rifle"]=macros::Value::numeric(1);
    macros::Condition c;c.metric="profile.is";c.text="Apex";near(macros::metric(c,snapshot).number,1,"profile condition");c.text="Other";near(macros::metric(c,snapshot).number,0,"profile mismatch");
    c.metric="hotkey.enabled";c.text="Default/Rifle";near(macros::metric(c,snapshot).number,1,"named hotkey enabled");c.metric="hotkey.active";near(macros::metric(c,snapshot).number,0,"enabled does not mean held active");
}
void scopeParameters(){
    control::RecoveredPidConfig p;p.algorithm=4;p.prediction.x.fill(3);p.prediction.y.fill(2);control::upgradePrediction(p.prediction);
    p.prediction.enabled[1]=0;
    control::ObservedPrediction predictor;auto out=predictor.update({100,100,24,64},{112,132},{},{200,100},{1,1},.01,p,1,true,false,true,320,1000000,0);
    near(out.applied.x,0,"scope enable disables X");near(out.applied.y,0,"scope enable disables Y");
    for(int i=0;i<30;++i)out=predictor.update({100,100,24,64},{112,132},{},{200,100},{1,1},.01,p,2,true,false,true,320,1010000+i*10000,0);
    near(out.strength.x,3,"other scope reaches its own strength after existing scope blend");
    p.prediction.nearSize[2]=20;p.prediction.farSize[2]=5;p.prediction.nearEnabled[2]=0;
    for(int i=0;i<200;++i)out=predictor.update({100,100,24,64},{112,132},{},{200,100},{1,1},.01,p,2,true,false,true,320,1400000+i*10000,0);
    near(out.applied.x,0,"near endpoint independently disables lead");
    HotkeyProfile h;h.recovered_pid.algorithm=4;h.recovered_pid.prediction=p.prediction;hotkey_pid::snapshot(h,0);
    QTemporaryDir directory;const auto path=directory.filePath("controller.json");HotkeyProfile restored;QString error;
    check(aim_controller_file::save(path,h,error),"v5 exports new mode");check(aim_controller_file::load(path,restored,error),"v5 imports new mode");check(restored.recovered_pid.algorithm==4,"new ID not retired");
    check(restored.recovered_pid.prediction==h.recovered_pid.prediction,"per-scope parameters roundtrip");
}
void helpPolicy(){
    hover_help::install();QWidget host;host.setAttribute(Qt::WA_AlwaysShowToolTips);auto* layout=new QVBoxLayout(&host);auto* spin=new QDoubleSpinBox;spin->setRange(0,100);layout->addWidget(FormKit::fieldRow(QStringLiteral("变向灵敏度"),spin));host.show();QApplication::processEvents();
    check(!spin->toolTip().isEmpty(),"missing field help supplied");spin->setToolTipDuration(30);
    QHelpEvent help(QEvent::ToolTip,QPoint(2,2),spin->mapToGlobal(QPoint(2,2)));QApplication::sendEvent(spin,&help);
    std::cerr<<"tooltip immediate="<<QToolTip::text().size()<<'\n';
    QEventLoop loop;QTimer::singleShot(150,&loop,&QEventLoop::quit);loop.exec();check(!QToolTip::text().isEmpty(),"global tooltip policy outlasts widget short timer");
    QEvent leave(QEvent::Leave);QApplication::sendEvent(spin,&leave);
}
void modelPersistence(){
    QTemporaryDir directory;const auto root=std::filesystem::path(directory.path().toStdWString());
    const modeltool_settings::Values values{{L"token",L"fixture-token+with-equals=="},{L"model_name",L"测试模型"},{L"vendor_id",L"fixture-vendor"}};
    const auto ini=root/L"tool.ini";check(modeltool_settings::save(ini.wstring(),values),"tool settings saved");
    check(modeltool_settings::load(ini.wstring(),{L"token",L"model_name",L"vendor_id"})==values,"tool token and unicode settings reopen exactly");
    wchar_t plain[128]{};GetPrivateProfileStringW(L"settings",L"token",L"",plain,128,ini.c_str());check(!plain[0],"Token is not stored in plaintext INI key");
    check(modeltool_settings::unprotectToken(L"DPAPI1:abcd").empty(),"invalid protected Token rejected");
    const auto path=root/L"engine.apcache";std::vector<unsigned char> plaintext(16384),loaded;for(size_t i=0;i<plaintext.size();++i)plaintext[i]=static_cast<unsigned char>(i%251);
    std::string error;const std::string fingerprint(64,'a');
    check(protected_engine_cache::save(path,fingerprint,plaintext,error),"engine cache saved atomically");
    check(protected_engine_cache::load(path,fingerprint,loaded,error)&&loaded==plaintext,"engine cache reopens exact serialized bytes");
    const auto prior=loaded;check(!protected_engine_cache::load(path,std::string(64,'b'),loaded,error)&&loaded==prior,"another model/settings fingerprint rejected atomically");
    {std::fstream file(path,std::ios::binary|std::ios::in|std::ios::out);file.seekg(-1,std::ios::end);char altered=0;file.read(&altered,1);altered^=0x55;file.seekp(-1,std::ios::end);file.write(&altered,1);}
    check(!protected_engine_cache::load(path,fingerprint,loaded,error),"tampered engine cache rejected");
    check(protected_engine_cache::save(path,fingerprint,plaintext,error),"invalid cache replaced by complete new cache");
    check(protected_engine_cache::load(path,fingerprint,loaded,error)&&loaded==plaintext,"replacement cache loads");
}
void tunedPrediction(){
    for(float strength:{.7f,3.f}){
        control::RecoveredPidConfig fast,slow;fast.prediction.x.fill(strength);fast.prediction.y.fill(strength);control::upgradePrediction(fast.prediction);
        slow=fast;fast.prediction.scopeSmoothing.fill(0);slow.prediction.scopeSmoothing.fill(100);
        control::ObservedPrediction a,b;control::ObservedPrediction::Result ar,br;control::Vec2 position{112,132};
        for(int i=0;i<50;++i){const double v=i<30?0:200;position+=control::Vec2{v*.005,v*.005};
            ar=a.update({position.x-12,position.y-32,24,64},position,{},{v,v},{1,1},.005,fast,0,true,false,true,320,1000000+i*5000,0);
            br=b.update({position.x-12,position.y-32,24,64},position,{},{v,v},{1,1},.005,slow,0,true,false,true,320,1000000+i*5000,0);
            if(i==37){check(ar.applied.x>br.applied.x+.02,"smoothing changes X construction at both below/above one");check(ar.applied.y>br.applied.y+.02,"smoothing changes Y construction");}
        }
    }
}
void pixelOffsets(){
    using namespace control;
    AimPointConfig cfg;cfg.pixelX=cfg.pixelY=true;cfg.pixelXMin=cfg.pixelXMax=10;cfg.pixelYMin=cfg.pixelYMax=15;
    for(double size:{10.,25.5,150.25}){const Box box{300-size/2,300-size/2,size,size};
        const auto point=computeAnchor(box.center(),box,cfg,8);near(point.x,310,"pixel X independent of box width");near(point.y,285,"positive pixel Y points upward");
        ControllerConfig cc;cc.frameWidth=cc.frameHeight=cc.fovWidth=cc.fovHeight=640;cc.buckets.byClassId={Bucket::Aim};cc.aimPoint=cfg;
        for(int mode:{1,2,4}){RecoveredAimController controller;RecoveredPidConfig p;p.algorithm=mode;controller.setConfig(cc,p);
            ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=.01;in.nowUs=in.observationTimeUs=1000000;in.frameIndex=in.captureSequence=1;in.detectionFrameFresh=true;in.candidates={{{box},0,.99}};
            const auto out=controller.update(in);check(out.hasTarget,"actual controller accepts pixel target");near(out.anchor.x,310,"full controller does not ratio-round pixel X");near(out.anchor.y,285,"full controller does not ratio-round pixel Y");
        }
    }
    cfg.pixelXMin=-40;cfg.pixelXMax=40;cfg.pixelYMin=-20;cfg.pixelYMax=30;cfg.motionMode=3;
    AimPointMotion motion;const Box small{295,295,10,10};bool outside=false;
    for(int i=0;i<500;++i){const auto base=computeAnchor(small.center(),small,cfg,7);const auto m=motion.update(base,small.center(),small,cfg,7,.01);
        check(m.point.x>=260&&m.point.x<=340&&m.point.y>=270&&m.point.y<=320,"pixel motion obeys pixel interval");outside|=std::abs(m.point.x-300)>5;}
    check(outside,"pixel offset not silently clamped to box");
    HotkeyAimClass a;a.class_id=3;a.offset_mode=1;a.pixel_x_min=-10;a.pixel_x_max=30;a.pixel_y_min=12;a.pixel_y_max=20;a.y_offset=.7f;
    AimOffsetEditor editor;editor.load(a);auto* mode=editor.findChild<QComboBox*>("offsetMode");auto* x=editor.findChild<QDoubleSpinBox*>("offsetXMin");
    HotkeyAimClass saved=a;int commits=0;editor.onChanged=[&](const auto& v){saved=v;++commits;};
    near(x->value(),-10,"pixel units load");mode->setCurrentIndex(0);near(x->value(),.5,"ratio value retained on mode change");x->setValue(.3);mode->setCurrentIndex(1);near(x->value(),-10,"pixel value retained after editing ratio");
    x->setValue(-15);mode->setCurrentIndex(0);near(x->value(),.3,"ratio value independently saved");check(saved.offset_mode==0&&saved.pixel_x_min==-15&&commits==5,"mode changes commit only intentional edits");
    Config source;source.hotkeys.resize(1);source.hotkeys[0].aim_classes={saved};source.hotkeys[0].ctl_offset_mode=1;source.hotkeys[0].ctl_pixel_x_min=9;source.hotkeys[0].ctl_pixel_x_max=19;
    QTemporaryDir temp;const auto ini=temp.filePath("offset.ini").toStdString();check(source.saveConfig(ini),"pixel INI saves");Config loaded;check(loaded.loadConfig(ini),"pixel INI reopens");
    const auto& actual=loaded.hotkeys[0].aim_classes.at(0);check(actual.offset_mode==0&&actual.pixel_x_min==-15&&actual.pixel_y_min==12,"both class units saved even inactive");near(actual.x_offset,.3,"ratio unchanged on save",1e-6);
    auto flat=runtime::aim_loop::flattenProfile(loaded.hotkeys[0],640,{},loaded);const auto controlConfig=runtime::aim_loop::toControllerConfig(flat);
    check(controlConfig.aimPoint.pixelX&&controlConfig.aimPoint.pixelXMin==9&&controlConfig.classAimPoints[0].offsetMode==0,"production flatten maps independent class/default units");
    {QFile old(temp.filePath("legacy.ini"));check(old.open(QIODevice::WriteOnly),"legacy fixture opens");old.write("[hotkey.0]\naim_classes = 2:0.7:0.8:0.2:0.3:0.4\n");old.close();Config legacy;check(legacy.loadConfig(old.fileName().toStdString())&&legacy.hotkeys[0].aim_classes.at(0).offset_mode==0,"legacy class defaults ratio");}
    editor.resize(500,155);editor.show();QApplication::processEvents();check(editor.grab().save("D:/Kaochuan/Apotheosis/build/local-release/pipeline-checks/nov19-optic-model/ui/offset-editor.png"),"offset editor render");
}
void aimPage(const QString& output = QStringLiteral("D:/Kaochuan/Apotheosis/build/local-release/pipeline-checks/nov19-optic-model/ui")){
    config=Config{};config.hotkeys.resize(1);auto& h=config.hotkeys[0];h.group="Fixture";config.active_hotkey_group="Fixture";h.aim_classes.resize(1);h.aim_classes[0].class_id=0;h.keys={"RightMouseButton"};
    h.recovered_pid.algorithm=h.recovered_scope_pid.algorithm=h.recovered_secondary_pid.algorithm=1;
    AimSettingsPage page;page.resize(1100,920);page.show();QApplication::processEvents();
    auto* marker = page.findChild<QLabel*>("pname");
    check(marker && marker->toolTip()==QStringLiteral("已启用"),"hotkey list shows enabled even while key is released");
    page.findChild<QCheckBox*>("followActiveAimHotkey")->setChecked(false);
    runtime::g_active_hotkey_index=0; pump(120);
    check(marker->toolTip()==QStringLiteral("当前生效"),"live hotkey highlight works with selection follow disabled");
    runtime::g_active_hotkey_index=-1; pump(120);
    h.enabled=false; pump(120);
    check(marker->toolTip()==QStringLiteral("未生效"),"list refreshes activation when keyboard changes config without a held key");
    h.enabled=true;
    auto* block=page.findChild<QCheckBox*>("blockAimHotkey");
    auto* secondOnly=page.findChild<QCheckBox*>("blockSecondKeyOnly");
    auto* keysChord=page.findChild<QCheckBox*>("keyChord");
    auto* secondKey=page.findChild<QComboBox*>("keyComboSecond");
    h.enabled=false;
    page.hide();page.show();QApplication::processEvents();
    check(block->isHidden()&&secondOnly->isHidden(),"disabled hotkey hides unavailable blocking controls");
    page.findChild<QCheckBox*>("hotkeyEnabled")->setChecked(true);
    check(!block->isHidden()&&secondOnly->isHidden(),"valid single key exposes only general blocking");
    keysChord->setChecked(true);
    check(block->isHidden(),"incomplete chord hides blocking");
    secondKey->setCurrentIndex(secondKey->findData("X2MouseButton"));
    check(!block->isHidden()&&secondOnly->isHidden(),"complete chord can configure blocking");
    block->setChecked(true);
    check(!secondOnly->isHidden(),"second-only option appears once blocking is enabled");
    secondOnly->setChecked(true);
    keysChord->setChecked(false);
    check(secondOnly->isHidden()&&h.block_second_key_only,"hidden chord preference remains saved");
    const auto formerBackend=config.input_method;
    config.input_method="OLIVERBOX";
    pump(270);
    check(block->isHidden(),"Five Box direct connection hides physical blocking");
    config.input_method=formerBackend;
    auto* secondaryDistance=page.findChild<QCheckBox*>("worldDistanceAimAllowed1");
    check(secondaryDistance&&secondaryDistance->isChecked(),"distance segmentation preserves existing default");
    secondaryDistance->setChecked(false);
    check(h.world_distance_aim_allowed==std::array{true,false,true},"distance segmentation edit only toggles the selected bank");
    check(!page.findChild<QCheckBox*>("aimXWeakeningEnabled") &&
          !page.findChild<QPushButton*>("aimRegionsEditor") &&
          !page.findChild<QWidget*>("aimPointMotionEditor"),"retired aim controls are absent");
    auto* tabs=page.findChild<QTabWidget*>("aimSettingsGroups");auto* algorithm=page.findChild<QComboBox*>("recoveredAlgorithm");check(tabs&&algorithm,"real aim tab and PID selector exist");
    int prediction=-1,offset=-1;for(int i=0;i<tabs->count();++i){if(tabs->tabText(i)==QStringLiteral("预测设置"))prediction=i;if(tabs->tabText(i)==QStringLiteral("瞄点偏移"))offset=i;}
    check(prediction>=0&&offset>=0&&!tabs->isTabVisible(prediction),"plain observed hides prediction tab");
    auto* lead=page.findChild<QDoubleSpinBox*>("recoveredLeadHalfBox");check(lead&&!lead->parentWidget()->isHidden(),"plain observed restores scalar lead");
    algorithm->setCurrentIndex(algorithm->findData(4));QApplication::processEvents();check(h.recovered_pid.algorithm==4&&tabs->isTabVisible(prediction),"selecting predictive reveals real tab");check(lead->parentWidget()->isHidden(),"predictive hides scalar lead");
    tabs->setCurrentIndex(prediction);auto* smooth=page.findChild<QDoubleSpinBox*>("predictionSmoothing");smooth->setValue(73);check(h.recovered_pid.prediction.scopeSmoothing[0]==73,"embedded predictor edits active bank");
    auto* adsEnabled=page.findChild<QCheckBox*>("opticAdsKeyEnabled");
    auto* adsKey=page.findChild<QComboBox*>("opticAdsKey");
    auto* adsMode=page.findChild<QComboBox*>("opticAdsKeyMode");
    check(adsEnabled&&adsKey&&adsMode&&!adsEnabled->isChecked()&&!adsKey->isEnabled(),"custom ADS starts disabled in the desktop editor");
    adsEnabled->setChecked(true);
    adsKey->setCurrentIndex(adsKey->findData("F6"));
    adsMode->setCurrentIndex(1);
    check(config.optic_ads_key_enabled&&config.optic_ads_key=="F6"&&config.optic_ads_key_toggle,
          "desktop key picker and tap mode publish the selected setting");
    auto* opticsStatus=page.findChild<QLabel*>("opticRecognitionStatus");
    check(opticsStatus&&opticsStatus->text().contains(QStringLiteral("当前使用 1×")),"inactive custom gate shows effective 1x");
    adsMode->setCurrentIndex(0);
    check(!config.optic_ads_key_toggle,"desktop hold mode applies independently");
    algorithm->setCurrentIndex(algorithm->findData(2));QApplication::processEvents();check(!tabs->isTabVisible(prediction),"classic hides prediction");
    algorithm->setCurrentIndex(algorithm->findData(4));QApplication::processEvents();check(h.recovered_pid.prediction.scopeSmoothing[0]==73,"predictive bank survives PID switches");
    tabs->setCurrentIndex(offset);QApplication::processEvents();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);auto* editor=page.findChild<QWidget*>("aimClassOffsets_0");check(editor,"offset controls located inside aim tab");
    auto* aimMode=page.findChild<QComboBox*>("aimMode");
    check(aimMode&&aimMode->isVisible()&&aimMode->count()==4,
          "aim source includes a fourth per-hotkey ballistic choice");
    auto* nearest=page.findChild<QCheckBox*>("aimNearestY");
    check(nearest&&nearest->isVisible()&&!nearest->isChecked(),"nearest Y is available in the offset tab");
    nearest->setChecked(true);
    check(h.ctl_nearest_y,"nearest Y button updates only the editing hotkey");
    aimMode->setCurrentIndex(1);
    check(h.crosshair_detect_enabled&&!h.laser_detect_enabled,"crosshair choice enters active hotkey immediately");
    aimMode->setCurrentIndex(2);
    check(!h.crosshair_detect_enabled&&h.laser_detect_enabled,"laser choice enters active hotkey immediately");
    h.ballistic_plan="c:1";
    aimMode->setCurrentIndex(3);
    check(aimSourceOf(h)==HotkeyAimSource::Ballistic&&!h.crosshair_detect_enabled&&!h.laser_detect_enabled,
          "ballistic choice is a mutually exclusive aim source");
    aimMode->setCurrentIndex(1);
    check(aimSourceOf(h)==HotkeyAimSource::Crosshair&&h.ballistic_plan=="c:1",
          "switching modes preserves the stored ballistic binding");
    QTemporaryDir modeDir;
    const auto savedPath=modeDir.filePath("mode.ini").toStdString();
    Config loadedMode;
    check(config.saveConfig(savedPath)&&loadedMode.loadConfig(savedPath)&&
          loadedMode.hotkeys[0].ballistic_aim_mode==false&&loadedMode.hotkeys[0].ctl_nearest_y,
          "explicit mode and nearest Y survive save and reopen");
    aimMode->setCurrentIndex(3);
    const auto* standalone=page.findChild<QWidget*>("ballisticPlans");
    check(standalone==nullptr && !page.findChild<QWidget*>("recoilLineEditor"),
          "standalone ballistic library is outside the aim settings");
    check(!page.findChild<QCheckBox*>("aimClassWeakeningX_0") && h.aim_classes[0].y_weakening_enabled,
          "class editor keeps Y weakening after removing horizontal weakening");
    auto* mode=editor->findChild<QComboBox*>("offsetMode");mode->setCurrentIndex(1);editor->findChild<QDoubleSpinBox*>("offsetYMin")->setValue(12);
    check(h.aim_classes[0].offset_mode==1&&h.aim_classes[0].pixel_y_min==12,"actual class row persists pixels");
    check(mode->currentIndex()==1&&editor->isVisible()&&editor->findChild<QDoubleSpinBox*>("offsetYMin")->suffix()==" px","visible current class row uses pixels");
    check(page.grab().save(output+QStringLiteral("/aim-offset-page.png")),"actual aim offsets tab renders");
    tabs->setCurrentIndex(prediction);QApplication::processEvents();check(page.grab().save(output+QStringLiteral("/prediction-page.png")),"embedded prediction tab renders");
    page.close();
}
void updatePopup(){
    QTemporaryDir temp;QSettings::setDefaultFormat(QSettings::IniFormat);QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    QApplication::setOrganizationName("ApotheosisFixture");QApplication::setApplicationName("Nov15Checks");
    QWidget parent;update_notice::show(&parent);auto dialogs=parent.findChildren<QDialog*>();check(dialogs.size()==1,"new update shows in main host");
    dialogs[0]->accept();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);update_notice::show(&parent);
    check(parent.findChildren<QDialog*>().empty(),"same update only shown once after acknowledgement");
}
void cooldown(){
    std::set<int> timings;
    for(int sample=0;sample<128;++sample){boss::AmTriggerFsm f;f.configure(boss::AmFireMode::SmartClick,20);boss::TriggerFsm::Input in;in.in_zone=in.target_present=true;in.now_ms=0;
        check(f.tick(in,false,0,1,100,0,0,0,20).press_left,"cooldown fixture starts click");check(f.releasePress(1000,100,20),"click releases to randomized cooldown");f.restartCooldown(1010);
        int elapsed=0;for(;elapsed<=121;++elapsed){in.now_ms=1010+elapsed;const auto out=f.tick(in,false,0,1,100,0,0,0,20);if(out.press_left)break;}
        check(elapsed>=80&&elapsed<=120,"next click respects sampled cooldown");timings.insert(elapsed);
    }
    check(timings.size()>10,"cooldown varies across actual click cycles");
    TriggerParams p;p.trigger_fire_mode=0;p.trigger_interval_jitter_ms=40;TriggerWorkflowEditor editor;editor.load(p);
    auto* jitter=editor.findChild<QSpinBox*>("triggerCooldownJitter");check(jitter&&jitter->isEnabled(),"cooldown jitter is actually editable for click mode");jitter->setValue(65);editor.save(p);check(p.trigger_interval_jitter_ms==65,"cooldown jitter persists independently");
}

void timedContinuousAndFlashFov() {
    boss::AmTriggerFsm fire;
    fire.configure(boss::AmFireMode::Continuous, 1000);
    auto tick = [&](int64_t now, bool hit = true) {
        return fire.tick({hit, true, 7, now, hit}, true, 0, 85, 0, 0, 0, 0, 0);
    };
    check(tick(100).press_left, "continuous begins with a single down");
    fire.confirmPress(107);
    check(!fire.releaseIfDue(191) && fire.pressed(), "sustained duration starts at the confirmed down");
    check(fire.releaseIfDue(192) && !fire.pressed(), "sustained release occurs without a new detection frame");
    for (int ms = 193; ms < 500; ++ms)
        check(!tick(ms, ms % 17 != 0).press_left && !fire.endTarget(ms),
              "no extra shot while the same hotkey remains held");
    fire.reset();
    check(tick(600).press_left && fire.reset(), "repress can fire and deactivation releases early");
    fire.configure(boss::AmFireMode::SmartContinuous, 1000);
    check(tick(700).press_left, "smart continuous still starts");
    fire.confirmPress(700);
    check(!fire.releaseIfDue(2000) && fire.endTarget(2000), "smart continuous still follows target loss");

    runtime::AutoFlashConfirmation confirmation;
    const std::map<int, runtime::AutoFlashRule> classOne{{1,{1,5,60}}};
    const std::map<int, runtime::AutoFlashRule> classTwo{{2,{2,8,30}}};
    check(!confirmation.observe(classOne,100)&&!confirmation.observe(classOne,120),
          "flash waits for continuous qualification");
    check(!confirmation.observe(classTwo,130)&&!confirmation.observe(classTwo,159)&&confirmation.observe(classTwo,160),
          "classes keep independent confirmation deadlines");
    check(!confirmation.observe({},161)&&!confirmation.observe(classTwo,190)&&
          !confirmation.observe(classTwo,800),"an empty observation or long capture gap restarts confirmation");
    const auto decoded=runtime::parseAutoFlashRules("0:5.0;1:9.0:250");
    check(decoded.size()==2&&decoded[0].confirmation_ms==0&&decoded[1].confirmation_ms==250&&
          runtime::joinAutoFlashRules(decoded)=="0:5.0;1:9.0:250","old rule format and per-class times roundtrip");

    control::DynamicFov fov;
    fov.configure({200,140},true,40,200,120);
    fov.follow({}, {}, .1);
    near(fov.radii().x,60,"FOV shrinks with an easing curve");
    const auto half = fov.radii().x;
    fov.release(.005);
    check(fov.radii().x>half,"FOV releases promptly in the reverse direction");
    for (int i=0;i<32;++i) { fov.follow({}, {}, .01); fov.release(.01); }
    near(fov.radii().x,100,"repeated interruptions do not strand FOV between bounds");
    fov.follow({}, {}, .25);
    near(fov.radii().x,20,"FOV reaches its fully contracted size again");
    fov.release(.12);
    near(fov.radii().y,70,"FOV restores original rectangular dimensions");
}

void flashPageRegression() {
    config=Config{};
    config.hotkeys.resize(1);
    config.hotkeys[0].aim_classes.resize(1);
    config.hotkeys[0].aim_classes[0].class_id=7;
    AutoFlashPage page;
    auto* confirm=page.findChild<QSpinBox*>("autoFlashConfirmationMs");
    auto* threshold=page.findChild<QDoubleSpinBox*>("autoFlashArea");
    auto* add=page.findChild<QPushButton*>("autoFlashRuleAdd");
    check(confirm&&threshold&&add&&confirm->isEnabled()&&threshold->isEnabled(),"global flash timing editable with no classes");
    confirm->setValue(90);
    add->click();
    auto* perClass=page.findChild<QSpinBox*>("autoFlashRuleConfirmationMs");
    check(perClass&&perClass->value()==90&&!confirm->isEnabled()&&!threshold->isEnabled(),
          "adding a class seeds its timing and disables both global inputs");
    perClass->setValue(145);
    check(config.auto_flash_rules.size()==1&&config.auto_flash_rules[0].class_id==7&&
          config.auto_flash_rules[0].confirmation_ms==145&&config.auto_flash_confirmation_ms==90,
          "per-class timing keeps the stored global timing");
    page.resize(880,650);page.show();QApplication::processEvents();
    check(page.grab().save("auto-flash-confirmation.png"),"per-class confirmation controls render");
    auto* rule=perClass->parentWidget();
    rule->findChild<QPushButton*>()->click();
    check(config.auto_flash_rules.empty()&&confirm->isEnabled()&&threshold->isEnabled()&&confirm->value()==90,
          "removing the last rule restores both global controls and their original values");
}

void clickRecoilSettings() {
    config = Config{};
    config.hotkeys.resize(1);
    auto& hotkey = config.hotkeys.front();
    hotkey.group = config.active_hotkey_group = "Fixture";
    hotkey.aim_classes.resize(1);
    hotkey.aim_classes[0].class_id = 0;
    hotkey.aim_classes[0].min_conf = .2f;

    TriggerParams trigger;
    trigger.trigger_fire_mode = 1;
    TriggerWorkflowEditor workflow;
    workflow.load(trigger);
    auto* gap = workflow.findChild<QSpinBox*>("triggerClickGap");
    auto* spread = workflow.findChild<QSpinBox*>("triggerClickGapJitter");
    auto* latch = workflow.findChild<QCheckBox*>("triggerClickUntilRelease");
    check(gap && spread && latch && gap->isEnabled() && latch->isEnabled(), "repeat settings exposed for normal click");
    check(gap->value() == -1 && spread->value() == -1 && !latch->isChecked(), "legacy settings inherit cooldown by default");
    gap->setValue(1000); spread->setValue(25); latch->setChecked(true);
    check(!workflow.findChild<QSpinBox*>("triggerLossDelay")->isEnabled(), "latch takes precedence over finite loss delay");
    workflow.save(trigger);
    applyTriggerParams(hotkey, trigger);
    hotkey.secondary_trigger_custom = true;
    hotkey.secondary_trigger.trigger_click_gap_ms = 95;

    AimSettingsPage aim;
    aim.resize(900, 650); aim.show(); QApplication::processEvents();
    auto* field = aim.findChild<QDoubleSpinBox*>("aimClassConfidence_0");
    check(field && field->buttonSymbols() == QAbstractSpinBox::NoButtons, "class confidence is a manual decimal field");
    const QPointF pos = field->rect().center();
    QWheelEvent wheel(pos, field->mapToGlobal(pos.toPoint()), {}, {0, 120}, Qt::NoButton,
                      Qt::NoModifier, Qt::ScrollUpdate, false);
    QApplication::sendEvent(field, &wheel);
    near(field->value(), .2, "scrolling cannot modify class confidence");
    auto* input = field->findChild<QLineEdit*>();
    check(input, "manual confidence editor found");
    input->setText(field->locale().toString(.375, 'f', 3));
    QKeyEvent enter(QEvent::KeyPress, Qt::Key_Return, Qt::NoModifier);
    QApplication::sendEvent(field, &enter);
    near(hotkey.aim_classes[0].min_conf, .375, "typed confidence commits to the selected class");

    QTemporaryDir directory;
    const auto ini = directory.filePath("roundtrip.ini").toStdString();
    check(config.saveConfig(ini), "temporary INI saved");
    Config loaded;
    check(loaded.loadConfig(ini), "trigger settings reload");
    check(loaded.hotkeys[0].trigger_click_until_release && loaded.hotkeys[0].trigger_click_gap_ms == 1000 &&
          loaded.hotkeys[0].trigger_click_gap_jitter_ms == 25 && loaded.hotkeys[0].secondary_trigger.trigger_click_gap_ms == 95,
          "main and alternate click settings save independently");
    near(loaded.hotkeys[0].aim_classes[0].min_conf, .375, "manual confidence survives INI round trip");
}
void yBoundsAndSwitches(){
    using namespace control;
    for(int mode:{1,2,4})for(double cy:{270.,300.,340.}){
        ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;cfg.buckets.byClassId={Bucket::Aim};cfg.yWeakeningEnabled=true;cfg.yWeakeningTopPercent=70;cfg.yWeakeningBottomPercent=20;
        RecoveredPidConfig p;p.algorithm=mode;p.prediction.y.fill(10);RecoveredAimController c;c.setConfig(cfg,p);
        ControlInput in;in.cross={312,cy};in.dtSec=in.trackingDtSec=.01;in.nowUs=in.observationTimeUs=1000000;in.frameIndex=in.captureSequence=1;in.detectionFrameFresh=true;in.firing=true;in.candidates={{{300,250,24,100},0,.99}};
        const auto out=c.update(in);check(out.hasTarget,"weak Y actual controller target");near(out.anchor.y,std::clamp(cy,280.,330.),"Y weakening respects both boundaries");near(out.predictionOffset.y,0,"Y weakening overrides forecast Y");
    }
    for(int mode:{1,2,4}){
        ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;cfg.buckets.byClassId={Bucket::Aim};cfg.targetSwitchDelayMs=100;
        cfg.dynamicFovEnabled=true;cfg.dynamicFovSize=12;cfg.dynamicFovShrinkMs=0;cfg.dynamicFovExpandMs=500;
        RecoveredPidConfig p;p.algorithm=mode;RecoveredAimController c;c.setConfig(cfg,p);int waited=0;bool resumed=false;int64_t start=0;
        for(int i=0;i<80;++i){ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=.01;in.nowUs=in.observationTimeUs=1000000+i*10000;in.frameIndex=in.captureSequence=i+1;in.detectionFrameFresh=true;
            in.candidates={{{i<20?280.:400.,280,24,64},0,.99}};const auto out=c.update(in);
            if(i==0)check(out.hasTarget,"first target does not incur switch delay");
            if(i==20)check(out.idleReason==ControlOutput::IdleReason::SwitchDelay,"new target starts the plain timer on the first frame despite a narrowed FOV");
            if(i==30)check(out.hasTarget,"configured time is sufficient despite slow FOV expansion");
            if(out.idleReason==ControlOutput::IdleReason::SwitchDelay){if(!start)start=in.nowUs;++waited;check(!out.hasTarget&&!out.engaged&&out.counts.x==0&&out.counts.y==0,"switch wait sends no movement");}
            if(start&&out.hasTarget){check(in.nowUs-start>=100000,"actual switch waits full delay");resumed=true;}
        }
        check(waited>=10&&resumed,"actual branch waits then resumes new target");

        cfg.dynamicFovEnabled = false;
        cfg.buckets.byClassId = {Bucket::Aim, Bucket::Aim};
        cfg.classPriorityById = {1, 0};
        RecoveredAimController follow;
        follow.setConfig(cfg, p);
        int lockId = -1;
        for (int i = 0; i <= 20; ++i) {
            ControlInput in;
            in.cross = {320, 320}; in.dtSec = in.trackingDtSec = .01;
            in.nowUs = in.observationTimeUs = 1000000 + i * 10000;
            in.frameIndex = in.captureSequence = i + 1; in.detectionFrameFresh = true;
            in.candidates = {{{280. + i, 280, 24, 64}, 0, .99}};
            if (i >= 10) in.candidates.push_back({{400, 280, 24, 64}, 1, .99});
            const auto out = follow.update(in);
            if (i == 0) lockId = out.targetId;
            if (i < 20) check(out.engaged && out.targetId == lockId && out.targetClassId == 0,
                              "visible existing target is followed during switch confirmation");
            else check(out.engaged && out.targetClassId == 1, "challenger takes over at the deadline");
        }
    }
}
void horizontalWeakeningAndRecoil(){
    using namespace control;
    for (int mode : {1,2,4}) {
        ControllerConfig cfg;
        cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;
        cfg.buckets.byClassId={Bucket::Aim};
        cfg.xWeakeningEnabled=true;
        cfg.xWeakeningLeftPercent=25;cfg.xWeakeningRightPercent=75;
        RecoveredPidConfig pid;pid.algorithm=mode;pid.kpX=2;pid.kpY=2;pid.deadzoneX=0;pid.deadzoneY=0;
        for (double x : {295.,320.,345.}) {
            RecoveredAimController ctl;ctl.setConfig(cfg,pid);
            ControlInput in;in.cross={x,290};in.dtSec=in.trackingDtSec=.01;
            in.nowUs=in.observationTimeUs=1000000;in.frameIndex=in.captureSequence=1;
            in.firing=true;in.curveActive=true;in.candidates={{{300,280,40,60},0,.99}};
            const auto out=ctl.update(in);
            check(out.hasTarget,"X weakening controller acquires target");
            near(out.anchor.x,std::clamp(x,310.,330.),"X weakening uses both horizontal boundaries");
            near(out.anchor.y,310,"X weakening leaves vertical aimpoint intact");
            near(out.predictionOffset.x,0,"X weakening disables horizontal lead");
            if (x==320) check(out.deadzoneHoldX&&out.counts.x==0,"curve cannot break horizontal hold inside boundaries");
            if (x<310) check(out.counts.x>=0,"X weakening never directs correction away to the left");
            if (x>330) check(out.counts.x<=0,"X weakening never directs correction away to the right");
        }
        ClassAimPoint category;category.classId=0;category.xWeakeningEnabled=false;
        cfg.classAimPoints={category};
        RecoveredAimController ctl;ctl.setConfig(cfg,pid);
        ControlInput in;in.cross={302,290};in.dtSec=in.trackingDtSec=.01;
        in.nowUs=in.observationTimeUs=1000000;in.frameIndex=in.captureSequence=1;
        in.firing=true;in.candidates={{{300,280,40,60},0,.99}};
        const auto recoil=runtime::recoilAlongLine(20,-45);
        in.aimpointRecoilXpx=recoil.x;in.aimpointRecoilYpx=recoil.y;
        const auto out=ctl.update(in);
        near(out.anchor.x,320+recoil.x,"class opt-out retains the horizontal recoil trajectory");
        near(out.anchor.y,310+recoil.y,"diagonal recoil also moves the vertical aimpoint");
        near(recoil.norm(),20,"drawn direction keeps configured displacement");
    }
    Config source;source.hotkeys.resize(1);auto& h=source.hotkeys.front();
    h.aimpoint_recoil_enabled=true;
    h.world_distance_aim_allowed={false,true,false};h.x_weakening_enabled=true;
    h.x_weakening_left_percent=25;h.x_weakening_right_percent=75;h.x_weakening_return_strength=.5;
    h.aim_classes.resize(1);h.aim_classes[0].x_weakening_enabled=false;
    source.aimpoint_recoil_angle_deg=-45;
    QTemporaryDir temp;const auto path=temp.filePath("aim-controls.ini").toStdString();
    check(source.saveConfig(path),"aim controls config saves");Config loaded;check(loaded.loadConfig(path),"aim controls config reopens");
    const auto& saved=loaded.hotkeys.front();
    check(!saved.crosshair_detect_enabled&&!saved.laser_detect_enabled&&saved.aimpoint_recoil_enabled&&loaded.aimpoint_recoil_angle_deg==-45,
          "recoil mode and drawn direction persist together");
    check(saved.world_distance_aim_allowed==h.world_distance_aim_allowed&&saved.x_weakening_enabled&&
          saved.x_weakening_left_percent==25&&saved.x_weakening_right_percent==75&&saved.x_weakening_return_strength==.5,
          "distance banks and horizontal bounds persist independently");
    auto old=saved;
    old.ctl_nearest_y=true;old.ctl_regions_enabled=true;old.ctl_region_switch_delay_ms=150;old.ctl_aim_motion_mode=3;
    old.aim_classes.front().regions_override=old.aim_classes.front().regions_enabled=true;
    const auto ctl=runtime::aim_loop::toControllerConfig(runtime::aim_loop::flattenProfile(old,640,{},loaded));
    check(!ctl.xWeakeningEnabled && ctl.aimPoint.nearestY && !ctl.aimPoint.regionsEnabled &&
          ctl.aimPoint.regionSwitchDelayMs==0 && ctl.aimPoint.motionMode==0 && !ctl.classAimPoints.front().regionsOverride,
          "nearest Y maps to the production controller while retired aim modes stay out");
}
void captureChord(){
    QTemporaryDir temp;config=Config{};config.auto_capture_enabled=true;config.auto_capture_on_detection=false;config.auto_capture_force_all=true;config.auto_capture_force_keys={"LeftMouseButton","RightMouseButton"};config.auto_capture_cooldown_ms=0;
    config.auto_capture_any_detection=true;config.auto_capture_output_dir=temp.path().toStdString();config.auto_capture_profile_subdir=config.auto_capture_date_subdir=false;config.auto_capture_format="png";
    shouldExit=false;fixtureButtons=1;AutoCapture::clear_frames();const int initial=AutoCapture::g_saved_total.load();std::thread worker(AutoCapture::auto_capture_thread);
    const cv::Mat image(64,64,CV_8UC3,cv::Scalar(50,100,150));uint64_t sequence=100;
    auto frame=[&]{const auto stamp=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();runtime::FrameContext context{++sequence,stamp,64,64,false};
        AutoCapture::submit_frame(image,context);{std::lock_guard lock(detectionBuffer.mutex);detectionBuffer.boxes={{20,20,24,30}};detectionBuffer.precise_boxes={{20,20,24,30}};detectionBuffer.classes={0};detectionBuffer.confidences={.99};detectionBuffer.bumpVersionLocked(context);}detectionBuffer.cv.notify_all();pump(70);};
    frame();check(AutoCapture::g_saved_total==initial,"one key plus high confidence cannot bypass chord");
    fixtureButtons=3;frame();std::cerr<<"chord saved="<<AutoCapture::g_saved_total-initial<<'\n';check(AutoCapture::g_saved_total==initial+1,"both held writes one fresh real image");
    fixtureButtons=2;frame();check(AutoCapture::g_saved_total==initial+1,"releasing either key stops saving even with detection");
    {std::lock_guard lock(configMutex);config.auto_capture_on_detection=true;}
    frame();check(AutoCapture::g_saved_total==initial+2,"recognition captures off-lock even when the configured force chord is incomplete");
    shouldExit=true;detectionBuffer.cv.notify_all();worker.join();shouldExit=false;AutoCapture::clear_frames();fixtureButtons=0;
    check(QDir(temp.path()).entryList({"*.png"},QDir::Files).size()==2,"force chord and independent recognition each save one image");
    AutoCapturePage page;auto* method=page.findChild<QComboBox*>("autoCaptureForceMode");check(method&&method->currentIndex()==1,"real capture page loads chord mode");method->setCurrentIndex(0);check(!config.auto_capture_force_all,"capture page saves arbitrary vs all mode");
}
void logs(){
    QTemporaryDir temp;const auto cwd=QDir::currentPath();check(QDir::setCurrent(temp.path()),"isolate log paths");config.disk_logs_enabled=false;runtime::diskLogsEnabled=false;
    StatsPage page;auto* toggle=page.findChild<QCheckBox*>("diskLogsEnabled");check(toggle&&!toggle->isChecked()&&!runtime::latency::fileLogActive(),"logs initially off");
    toggle->setChecked(true);check(runtime::latency::fileLogActive()&&config.disk_logs_enabled,"monitor toggle starts real logging");const auto path=runtime::latency::fileLogPath();runtime::latency::detail::logLine("fixture-on");
    toggle->setChecked(false);const auto length=std::filesystem::file_size(path);runtime::latency::detail::logLine("fixture-off");pump(80);check(std::filesystem::file_size(path)==length&&!runtime::latency::fileLogActive(),"log off prevents further disk writes");
    toggle->setChecked(true);const auto next=runtime::latency::fileLogPath();check(next!=path&&std::filesystem::file_size(path)==length,"toggle restart preserves previous log");toggle->setChecked(false);
    config.disk_logs_enabled=true;ConfigManager::instance().notifyRuntimeReloaded();check(toggle->isChecked(),"log UI tracks configuration reload");config.disk_logs_enabled=false;runtime::diskLogsEnabled=false;
    QDir::setCurrent(cwd);
}
void namedMacroConditions(){
    Config cfg;cfg.hotkeys.resize(2);cfg.active_hotkey_group="Fixture";cfg.hotkeys[0].group="Fixture";cfg.hotkeys[0].name="Rifle";cfg.hotkeys[0].enabled=true;cfg.hotkeys[1].group="Other";cfg.hotkeys[1].name="Sniper";
    macros::RuleSnapshot snapshot;macros::appendProfileConditions(snapshot,cfg,0);macros::Condition condition;condition.metric="hotkey.active";condition.text="Fixture/Rifle";near(macros::metric(condition,snapshot).number,1,"production snapshot binds named active hotkey");
    cfg.hotkeys[0].enabled=false;snapshot={};macros::appendProfileConditions(snapshot,cfg,0);near(macros::metric(condition,snapshot).number,0,"disabled named hotkey cannot be active");
    macros::Program program;condition.value=1;program.conditions={condition};MacroConditionList list;list.namedChoices=[](const auto&){return QStringList{"Fixture/Rifle","Other/Sniper"};};
    list.setProgram(program);auto* choices=list.findChild<QComboBox*>("macroCondition0Text");check(choices&&choices->count()==3,"macro named condition offers real selector");
    macros::Program edited;list.changed=[&](const auto& p){edited=p;};choices->setCurrentIndex(choices->findData(QStringLiteral("Other/Sniper")));check(edited.conditions[0].text=="Other/Sniper","macro named selector preserves condition identity");
}
void opticWorker(){
    const std::string path="D:/Kaochuan/Apotheosis/build/local-release/pipeline-checks/nov15-features/optic-references/3x_HCOG_View.jpg";
    const auto full=cv::imread(path);check(!full.empty(),"actual ADS test reference available");
    const auto image=full(cv::Rect(full.cols/2-320,full.rows/2-240,640,480)).clone();
    const auto ns=[] {return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();};
    runtime::optics::configure(true);runtime::optics::zoomKeys(false,false,false,true);
    for(int i=0;i<6;++i){runtime::optics::submit({},image,{},ns());pump(90);}
    auto recognized=runtime::optics::snapshot();check(recognized.selection.confirmed&&recognized.selection.scope==2,"real asynchronous CPU worker confirms3x without enrollment");
    pump(240);check(runtime::optics::snapshot().selection.confirmed,"worker retains confirmation during a capture gap");
    runtime::optics::configure(false);
    cv::Mat planar;cv::cvtColor(image,planar,cv::COLOR_BGR2YUV_I420);const size_t pixels=image.total();auto storage=std::make_shared<std::vector<uint8_t>>(pixels*3/2);
    std::copy(planar.data,planar.data+pixels,storage->data());for(size_t i=0;i<pixels/4;++i){(*storage)[pixels+2*i]=planar.data[pixels+i];(*storage)[pixels+2*i+1]=planar.data[pixels+pixels/4+i];}
    capture::RawNv12Frame raw;raw.storage=storage;raw.width=raw.stride=640;raw.height=480;raw.viewWidth=raw.viewHeight=320;raw.left=160;raw.top=80;raw.limitedRange=true;raw.colorMatrix=capture::Nv12ColorMatrix::Bt601;
    runtime::optics::configure(true);runtime::optics::zoomKeys(false,false,false,true);for(int i=0;i<6;++i){raw.captureNs=ns();runtime::optics::submit(raw,{},{},raw.captureNs);pump(90);}
    recognized=runtime::optics::snapshot();check(recognized.selection.confirmed&&recognized.selection.scope==2&&recognized.width==640&&recognized.height==480,"owned NV12 worker uses source outside software inference crop");
    runtime::optics::configure(false);check(!runtime::optics::snapshot().selection.confirmed&&runtime::g_predictionScope==0,"recognition disable clears selection");

    using namespace runtime::optics;
    configure(true);
    const auto tap = [](bool down) { zoomKeys(false,false,false,true,{true,true,"F7",down}); };
    const auto hold = [](bool down) { zoomKeys(false,false,false,true,{true,false,"F7",down}); };
    tap(false);
    for (int i=0;i<4;++i) {
        setAutomaticAds(true);
        submit({},image,{},ns());pump(90);
    }
    check(!snapshot().boundAdsActive&&snapshot().width==0&&runtime::g_predictionScope==0,
          "custom gate blocks inference despite ordinary and automatic ADS");
    tap(true); tap(true);
    check(snapshot().boundAdsActive,"tap mode only toggles on a new press");
    tap(false);
    for (int i=0;i<5;++i) { submit({},image,{},ns());pump(90); }
    check(snapshot().boundAdsActive&&snapshot().selection.confirmed&&runtime::g_predictionScope==2,
          "tap remains active after release and confirms 3x");
    submit({},image,{},ns());
    tap(true);
    pump(120);
    check(!snapshot().boundAdsActive&&snapshot().selection.scope==2&&runtime::g_predictionScope==0,
          "second tap returns to 1x and an in-flight frame cannot reopen the gate");
    tap(false);tap(true);
    check(snapshot().boundAdsActive&&runtime::g_predictionScope==2,"opening again restores remembered magnification");
    zoomKeys(false,false,false,true,{true,true,"F8",true});
    check(!snapshot().boundAdsActive&&runtime::g_predictionScope==0,"rebinding a held key cannot trigger a phantom tap");
    hold(false);hold(true);
    check(snapshot().boundAdsActive&&runtime::g_predictionScope==2,"hold mode enables recognition while pressed");
    hold(false);
    check(!snapshot().boundAdsActive&&runtime::g_predictionScope==0,"hold release returns to 1x even with ordinary ADS down");
    zoomKeys(false,false,false,true);
    check(runtime::g_predictionScope==2,"disabling custom binding restores ordinary ADS and the remembered optic");
    setAutomaticAds(false);
    configure(false);
}
void configBanks(){
    Config source;source.hotkeys.resize(1);auto& h=source.hotkeys[0];
    source.optic_zoom_listener_enabled=true;source.optic_zoom_key="F7";source.optic_zoom_reset_key="F9";
    source.optic_ads_key_enabled=true;source.optic_ads_key_toggle=true;source.optic_ads_key="GamepadLT";
    for(int bank=0;bank<3;++bank){auto& store=h.pid_parameters[bank];store.seed(hotkey_pid::active(h,bank));
        for(int id=0;id<5;++id){store.algorithms[id].kpX=float(1+bank+id*.1);store.algorithms[id].leadHalfBox=float(15+id+bank);control::upgradePrediction(store.algorithms[id].prediction);for(int m=0;m<6;++m){auto& f=store.algorithms[id].prediction;f.x[m]=float(id+bank+m*.01);f.y[m]=float(id+m*.01);f.scopeSmoothing[m]=float(10+id+m);f.nearResponse[m]=float(30+bank+m);}}
        hotkey_pid::active(h,bank)=store.algorithms[4];
    }
    QTemporaryDir temp;const auto ini=temp.filePath("banks.ini");check(source.saveConfig(ini.toStdString()),"15-bank configuration saved");Config loaded;check(loaded.loadConfig(ini.toStdString()),"15-bank configuration reloads");
    check(loaded.optic_zoom_listener_enabled&&loaded.optic_zoom_key=="F7"&&loaded.optic_zoom_reset_key=="F9","separate switch and reset bindings survive INI reload");
    check(loaded.optic_ads_key_enabled&&loaded.optic_ads_key_toggle&&loaded.optic_ads_key=="GamepadLT","custom ADS config round-trips in INI");
    for(int bank=0;bank<3;++bank){const auto expected=hotkey_pid::snapshot(h,bank),actual=hotkey_pid::snapshot(loaded.hotkeys[0],bank);
        for(const auto& field:control::pidParameterFields)near(hotkey_pid::active(loaded.hotkeys[0],bank).*field.member,control::simpleBallisticProfile(hotkey_pid::active(h,bank)).*field.member,"active predictive full coefficients survive INI",1e-5);
        for(int id=0;id<5;++id){near(actual.algorithms[id].kpX,expected.algorithms[id].kpX,"all archived and live gain banks preserved",1e-5);check(actual.algorithms[id].prediction==expected.algorithms[id].prediction,"all scopes preserved across15 banks");}}
    QString error;const auto json=temp.filePath("banks.json");check(aim_controller_file::save(json,h,error),"v5 banks save");HotkeyProfile reopened;check(aim_controller_file::load(json,reopened,error),"v5 banks read");check(aim_controller_file::parameterBanks(reopened)==aim_controller_file::parameterBanks(h),"v5 exact all5 algorithms and all3 banks");
    QFile file(json);check(file.open(QIODevice::ReadOnly),"read v5 fixture");auto object=QJsonDocument::fromJson(file.readAll()).object();file.close();object["version"]=4;check(file.open(QIODevice::WriteOnly),"write legacy-ID fixture");file.write(QJsonDocument(object).toJson());file.close();const auto previous=aim_controller_file::parameterBanks(reopened);check(!aim_controller_file::load(json,reopened,error)&&aim_controller_file::parameterBanks(reopened)==previous,"legacy schema rejects newID atomically");
}
void lanNew(){
    QTemporaryDir temp;const auto cwd=QDir::currentPath();check(QDir::setCurrent(temp.path()),"isolate new LAN test");config=Config{};config.hotkeys.resize(1);config.hotkeys[0].aim_classes.resize(1);
    for(int bank=0;bank<3;++bank)hotkey_pid::active(config.hotkeys[0],bank).algorithm=4;
    LanTuningServer server;QString error;int port=42100;while(port<42200&&!server.start(quint16(port),error))++port;check(server.running(),"new schema LAN server starts");const QUrl address(server.urls().last());const auto token=address.fragment().toUtf8();QNetworkAccessManager client;
    auto request=[&](const QString& path,const QJsonObject* body,int expected,QByteArray* raw = nullptr){QUrl url=address;url.setFragment({});url.setPath(path);QNetworkRequest req(url);req.setRawHeader("Authorization","Bearer "+token);req.setHeader(QNetworkRequest::ContentTypeHeader,"application/json");auto* reply=body?client.post(req,QJsonDocument(*body).toJson(QJsonDocument::Compact)):client.get(req);QEventLoop loop;QTimer timer;timer.setSingleShot(true);QObject::connect(reply,&QNetworkReply::finished,&loop,&QEventLoop::quit);QObject::connect(&timer,&QTimer::timeout,&loop,&QEventLoop::quit);timer.start(3000);loop.exec();check(reply->isFinished(),"new LAN request finishes");const int status=reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();if(status!=expected)std::cerr<<"HTTP "<<status<<" expected "<<expected<<'\n';check(status==expected,"new LAN status");const auto bytes=reply->readAll();if(raw)*raw=bytes;const auto result=QJsonDocument::fromJson(bytes).object();reply->deleteLater();return result;};
    QByteArray index, css;
    request("/",nullptr,200,&index);
    request("/style.css",nullptr,200,&css);
    check(index.contains("data-page=\"crosshair\"")&&index.contains("data-page=\"laser\"")&&
          index.contains("data-page=\"ballistic\"")&&css.contains("#d5b56b"),
          "actual LAN resources serve desktop-style navigation and palette");
    auto state=request("/api/state",nullptr,200);QJsonObject patch{{"scope","hotkey:0"},{"revision",state["revision"]},{"changes",QJsonObject{{"main.prediction.x_4",20.0},{"main.prediction.smoothing_4",77.0},{"main.prediction.response_4",91.0},{"class.0.offsetMode",QStringLiteral("按像素")},{"class.0.pixelX.min",-10.0},{"class.0.pixelX.max",20.0},{"targetSwitchDelayMs",130}}}};
    const auto archived=config.hotkeys[0].recovered_pid.prediction.x[4];
    state=request("/api/apply",&patch,200);const auto& h=config.hotkeys[0];check(h.aim_classes[0].offset_mode==1&&h.aim_classes[0].pixel_x_min==-10&&h.target_switch_delay_ms==130,"LAN pixel mode and target delay apply");near(h.recovered_pid.prediction.scopeSmoothing[3],77,"LAN per-optic smoothing");near(h.recovered_pid.prediction.scopeResponse[3],91,"LAN shared response");
    pump(160);patch["revision"]=state["revision"];
    patch["changes"]=QJsonObject{{"weakX.enabled",true},{"secondary.distanceAim",false}};
    request("/api/apply",&patch,400);
    check(!config.hotkeys[0].x_weakening_enabled&&config.hotkeys[0].world_distance_aim_allowed[1],
          "retired X weakening cannot modify a mixed remote batch");
    pump(160);
    patch["changes"]=QJsonObject{{"secondary.distanceAim",false}};
    state=request("/api/apply",&patch,200);
    check(config.hotkeys[0].world_distance_aim_allowed==std::array{true,false,true},
          "LAN can still set one world-model bank");
    pump(160);patch["revision"]=state["revision"];patch["changes"]=QJsonObject{{"class.0.pixelX.min",-5000.0},{"targetSwitchDelayMs",0}};request("/api/apply",&patch,400);check(config.hotkeys[0].target_switch_delay_ms==130&&config.hotkeys[0].aim_classes[0].pixel_x_min==-10,"bad pixel batch is atomic");
    pump(160);patch["changes"]=QJsonObject{{"main.prediction.x_6",30.0}};request("/api/apply",&patch,400);
    near(config.hotkeys[0].recovered_pid.prediction.x[4],archived,"hidden 6x value remains archived");
    pump(160);patch["scope"]="global";patch["changes"]=QJsonObject{{"optics.listener",true},{"optics.key","F7"},{"optics.resetKey","F9"},
         {"optics.ads.enabled",true},{"optics.ads.key","F6"},{"optics.ads.toggle",true}};
    state=request("/api/apply",&patch,200);check(config.optic_zoom_key=="F7"&&config.optic_zoom_reset_key=="F9","LAN saves distinct optic bindings");
    pump(160);
    patch["scope"]="hotkey:0";patch["revision"]=state["revision"];
    patch["changes"]=QJsonObject{{"aimSource",QStringLiteral("准星找色")},{"anchor.nearestY",true},
        {"crosshair.width",96},{"trigger.fireMode",QStringLiteral("持续")},{"trigger.fireDuration",175}};
    state=request("/api/apply",&patch,200);
    check(aimSourceOf(config.hotkeys[0])==HotkeyAimSource::Crosshair&&config.hotkeys[0].ctl_nearest_y&&
          config.hotkeys[0].crosshair.crosshair_rect_w==96&&config.crosshair_rect_w!=96&&
          config.hotkeys[0].trigger_fire_mode==2&&config.hotkeys[0].trigger_fire_duration==175,
          "LAN uses the same hotkey mode, nearest point, per-hotkey find color and timed trigger fields");
    pump(160);
    config.auto_flash_rules={{0,5.,50}};
    state=request("/api/state",nullptr,200);
    patch["scope"]="global";patch["revision"]=state["revision"];
    patch["changes"]=QJsonObject{{"flash.confirm",180},{"flash.class.0.confirm",125}};
    request("/api/apply",&patch,400);
    check(config.auto_flash_rules[0].confirmation_ms==50,"LAN rejects mixed changes to disabled global flash timing");
    pump(160);
    patch["changes"]=QJsonObject{{"flash.class.0.confirm",125}};
    request("/api/apply",&patch,200);
    check(config.auto_flash_rules[0].confirmation_ms==125,"LAN updates the chosen class confirmation");
    Config loaded;check(loaded.loadConfig(temp.filePath("config.ini").toStdString()),"new LAN edits saved on disk");check(loaded.hotkeys[0].aim_classes[0].pixel_x_min==-10&&loaded.hotkeys[0].recovered_pid.prediction.scopeSmoothing[3]==77&&loaded.optic_zoom_reset_key=="F9","LAN parameters and optic binding survive reopen");
    check(loaded.optic_ads_key_enabled&&loaded.optic_ads_key=="F6"&&loaded.optic_ads_key_toggle,"LAN binds and persists custom ADS independently of zoom keys");
    check(!loaded.hotkeys[0].x_weakening_enabled&&!loaded.hotkeys[0].world_distance_aim_allowed[1],
          "new LAN aim controls survive reload");
    server.stop();QDir::setCurrent(cwd);
}
void restoredObserved(){
    int steps=0;for(float strength:{1.1f,3.f,5.f}){
        control::ControllerConfig cfg;ballistic_trial_reference::ControllerConfig rc;cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=rc.frameWidth=rc.frameHeight=rc.fovWidth=rc.fovHeight=640;
        cfg.buckets.byClassId={control::Bucket::Aim};rc.buckets.byClassId={ballistic_trial_reference::Bucket::Aim};
        control::RecoveredPidConfig p;ballistic_trial_reference::RecoveredPidConfig rp;p.algorithm=rp.algorithm=1;p.leadHalfBox=rp.leadHalfBox=strength;p.feedforwardX=rp.feedforwardX=.02;p.followX=rp.followX=2;p.motionDelayMs=rp.motionDelayMs=10;
        control::RecoveredAimController current;ballistic_trial_reference::RecoveredAimController reference;current.setConfig(cfg,p);reference.setConfig(rc,rp);
        for(int k=0;k<600;++k){control::ControlInput in;ballistic_trial_reference::ControlInput ri;in.cross={320,320};ri.cross={320,320};in.dtSec=in.trackingDtSec=ri.dtSec=ri.trackingDtSec=.005;in.nowUs=in.observationTimeUs=ri.nowUs=ri.observationTimeUs=1000000+k*5000;in.frameIndex=in.captureSequence=ri.frameIndex=ri.captureSequence=k+1;in.detectionFrameFresh=ri.detectionFrameFresh=true;
            in.motionEventSum={.3*std::sin(k*.03),.2*std::cos(k*.02)};ri.motionEventSum={in.motionEventSum.x,in.motionEventSum.y};in.pendingMotionPx={.15,.1};ri.pendingMotionPx={.15,.1};
            if(k<200||k>202){const double x=300+40*std::sin(k*.02);in.candidates={{{x,270,24,64},0,.99}};ri.candidates={{{x,270,24,64},0,.99}};}
            same(current.update(in),reference.update(ri));++steps;
        }
    }
    std::cout<<"PASS "<<steps<<" original observed >1 exact full-controller reference steps\n";
    control::ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;cfg.buckets.byClassId={control::Bucket::Aim};
    for(int from:{1,2,4})for(int to:{1,2,4})if(from!=to){control::RecoveredAimController warm,fresh;control::RecoveredPidConfig p;p.algorithm=from;p.leadHalfBox=2;warm.setConfig(cfg,p);control::ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=.01;in.candidates={{{350,280,24,64},0,.99}};
        for(int i=0;i<50;++i){in.nowUs=in.observationTimeUs=1000000+i*10000;warm.update(in);}p.algorithm=to;warm.setConfig(cfg,p);fresh.setConfig(cfg,p);for(int i=0;i<50;++i){in.nowUs=in.observationTimeUs=2000000+i*10000;same(warm.update(in),fresh.update(in));}}
}
void novSampleUi(QApplication& app,const QString& image){
    config=Config{};config.hotkeys.resize(2);config.detection_resolution=416;config.adaptive_inference_size=true;
    for(auto& h:config.hotkeys)for(int b=0;b<3;++b)hotkey_pid::active(h,b).algorithm=4;
    config.optic_auto_enabled=false;runtime::g_predictionScope.store(1);PredictionPage page;page.resize(900,1100);page.show();app.processEvents();
    page.findChild<QComboBox*>("predictionEditingScope")->setCurrentIndex(1);page.findChild<QToolButton*>("predictionAdvanced")->setChecked(true);
    auto* nearButton=page.findChild<QPushButton*>("predictionSampleNear");auto* farButton=page.findChild<QPushButton*>("predictionSampleFar");
    check(nearButton&&farButton,"sampling buttons beside both fields");
    double height=64;int cls=0;bool visible=true,aimed=false;int width=416;
    QTimer producer;producer.setInterval(20);
    QObject::connect(&producer,&QTimer::timeout,&page,[&]{
        std::lock_guard<std::mutex> lock(detectionBuffer.mutex);detectionBuffer.boxes.clear();detectionBuffer.precise_boxes.clear();detectionBuffer.classes.clear();detectionBuffer.confidences.clear();
        if(visible){detectionBuffer.boxes={{196,int(160-height/2),24,int(height)}};detectionBuffer.precise_boxes={{196.f,float(160-height/2),24.f,float(height)}};detectionBuffer.classes={cls};detectionBuffer.confidences={.99f};}
        const auto stamp=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        runtime::FrameContext frame{uint64_t(detectionBuffer.version+1),stamp,width,320,aimed};detectionBuffer.bumpVersionLocked(frame);
    });producer.start();
    auto finish=[&]{QEventLoop loop;QTimer poll,timeout;poll.setInterval(20);timeout.setSingleShot(true);
        QObject::connect(&poll,&QTimer::timeout,&loop,[&]{if(!page.property("predictionSampling").toBool())loop.quit();});
        QObject::connect(&timeout,&QTimer::timeout,&loop,&QEventLoop::quit);poll.start();timeout.start(3000);loop.exec();
        check(!page.property("predictionSampling").toBool(),"sampling completes/cancels without blocking UI");};
    auto value=[&](bool near){const auto p=hotkey_pid::snapshot(config.hotkeys[0],0).algorithms[4].prediction;return near?p.nearSize[1]:p.farSize[1];};
    nearButton->click();check(page.property("predictionSampling").toBool(),"near capture started");finish();near(value(true),20,"near median captured");
    height=16;farButton->click();finish();near(value(false),5,"far median captured");
    check(config.hotkeys[0].recovered_pid.prediction.nearClass[1]==0,"sample class stored");
    near(hotkey_pid::snapshot(config.hotkeys[0],1).algorithms[4].prediction.nearSize[1],0,"sample does not write another bank");
    near(hotkey_pid::snapshot(config.hotkeys[1],0).algorithms[4].prediction.nearSize[1],0,"sample does not write another profile");
    nearButton->click();nearButton->click();check(!page.property("predictionSampling").toBool(),"same button cancels");near(value(true),20,"cancel preserves reference");
    visible=false;farButton->click();finish();near(value(false),5,"empty sampling preserves prior value");visible=true;
    cls=1;farButton->click();finish();near(value(false),5,"mismatched near/far classes rejected");cls=0;
    height=8;nearButton->click();finish();near(value(true),20,"reversed near/far references rejected");
    nearButton->click();config.ai_model+="-changed";finish();near(value(true),20,"model change cancels sample");
    samplingAimHotkey=0;nearButton->click();check(!page.property("predictionSampling").toBool(),"active aiming refuses sampling");samplingAimHotkey=-1;
    nearButton->click();QTimer::singleShot(150,&page,[&]{width=640;});finish();near(value(true),20,"geometry change cancels sample");width=416;
    page.findChild<QDoubleSpinBox*>("predictionNearSize")->setValue(3);
    page.findChild<QDoubleSpinBox*>("predictionNearReduction")->setValue(50);
    near(config.hotkeys[0].recovered_pid.prediction.scopeReduction[1],0,"invalid reference pair cannot enable reduction");
    height=64;nearButton->click();finish();near(value(true),20,"sampling can restart after cancellation");
    near(page.findChild<QDoubleSpinBox*>("predictionNearReduction")->value(),config.hotkeys[0].recovered_pid.prediction.scopeReduction[1],"sampling resynchronizes rejected pending edits");
    producer.stop();app.processEvents();check(!config.world.enabled,"sampling needs no world model");
    check(page.grab().save(image),"sampling page rendered");page.close();
}
#include "test_ui_refine.inc"
#include "test_chord_recoil.inc"
int main(int argc,char** argv){QApplication app(argc,argv);QTemporaryDir temp;QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    ApotheosisTheme::apply(app);QFile sheet("D:/Kaochuan/Apotheosis/shared/qt/style/theme.qss");check(sheet.open(QIODevice::ReadOnly),"application stylesheet available");app.setStyleSheet(QString::fromUtf8(sheet.readAll()));
    const auto fontId=QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/msyh.ttc"));const auto fonts=QFontDatabase::applicationFontFamilies(fontId);check(!fonts.empty(),"Chinese application font available");app.setFont(QFont(fonts.front(),10));
    if(argc>1&&QString::fromLocal8Bit(argv[1])==QStringLiteral("--ballistic-library")){ballisticLibraryRegression();std::cout<<"PASS "<<checks<<" ballistic checks\n";return 0;}
    if(argc>1&&QString::fromLocal8Bit(argv[1])==QStringLiteral("--chord-recoil")){chordRecoilRegression();yBoundsAndSwitches();std::cout<<"PASS "<<checks<<" recoil and switch checks\n";return 0;}
    if(argc>1&&QString::fromLocal8Bit(argv[1])==QStringLiteral("--ui-refine-only")){uiRefine(app);std::cout<<"PASS UI layout and vector exports\n";return 0;}
    if(argc>1&&QString::fromLocal8Bit(argv[1])==QStringLiteral("--capture-hotkeys")){
        captureChord();
        config=Config{};config.hotkeys.resize(2);config.active_hotkey_group="Fixture";
        for(auto& h:config.hotkeys)h.group="Fixture";
        config.hotkeys[0].keys={"RightMouseButton","X1MouseButton"};
        config.hotkeys[0].keys_chord=true;
        AimSettingsPage page;page.show();app.processEvents();
        auto* block=page.findChild<QCheckBox*>("blockAimHotkey");
        auto* second=page.findChild<QCheckBox*>("blockSecondKeyOnly");
        check(block && second,"combo mask controls available");
        block->setChecked(true);check(second->isEnabled(),"second key selectable for a chord");
        second->setChecked(true);
        check(config.hotkeys[0].block_second_key_only && !config.hotkeys[1].block_second_key_only,
              "only the edited hotkey stores the second key mask");
        std::cout<<"PASS capture conditions, force chord and per-hotkey controls\n";return 0;
    }
    if(argc>1&&QString::fromLocal8Bit(argv[1])==QStringLiteral("--trigger-recoil-only")){clickRecoilSettings();cooldown();timedContinuousAndFlashFov();yBoundsAndSwitches();std::cout<<"PASS "<<checks<<" trigger and recoil assertions\n";return 0;}
    if(argc>1&&QString::fromLocal8Bit(argv[1])==QStringLiteral("--combat-settings")){aimPage(QDir::currentPath());horizontalWeakeningAndRecoil();flashPageRegression();lanNew();std::cout<<"PASS "<<checks<<" combat settings assertions\n";return 0;}
    parity();opticState();switches();triggerRegion();sharesAndConditions();scopeParameters();helpPolicy();modelPersistence();tunedPrediction();pixelOffsets();aimPage();updatePopup();cooldown();yBoundsAndSwitches();captureChord();logs();namedMacroConditions();opticWorker();configBanks();lanNew();restoredObserved();novSampleUi(app,QStringLiteral("D:/Kaochuan/Apotheosis/build/local-release/pipeline-checks/nov19-optic-model/ui/near-sampling-page.png"));
    horizontalWeakeningAndRecoil();sharedNearDynamics();uiRefine(app);
    std::cout<<"PASS "<<checks<<" Nov15 initial core assertions\n";return 0;
}
