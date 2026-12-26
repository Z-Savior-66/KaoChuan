#include "pages/WorldModelPage.h"
#include "pages/AimpointRecoilPage.h"
#include "widgets/TopNavBar.h"
#include "pages/AutoCapturePage.h"
#include "pages/HeadBodyFusionPage.h"
#include "pages/AutoFlashPage.h"
#include "pages/LuaPage.h"
#include "lua/lua_runtime.h"
#include "widgets/AimRegionEditor.h"
#include "widgets/AimRegionSettingsDialog.h"
#include "widgets/AimPointMotionEditor.h"
#include "widgets/ToggleSwitch.h"
#include "widgets/WorldSceneView.h"
#include "config/config_bridge.h"
#include "config/ConfigManager.h"
#include "config/config.h"
#include "pages/SessionPage.h"
#include "depth/depth_worker.h"
#include "detector/detection_buffer.h"
#include "runtime/world_state.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFontDatabase>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTimer>
#include <QThread>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QElapsedTimer>
#include <QLabel>
#include <QTableWidget>
#include <QPlainTextEdit>
#include <QListWidget>
#include <chrono>
#include <iostream>
#include <mutex>

Config config;std::recursive_mutex configMutex;DetectionBuffer detectionBuffer;
namespace runtime_config { std::shared_ptr<const Config> read() { return std::make_shared<const Config>(config); } }
namespace runtime { std::atomic<int> g_active_hotkey_index{-1}; }
bool isAllKeysPressed(const std::vector<std::string>&) { return false; }
std::atomic<bool> detector_model_changed{false};
ConfigBridge::ConfigBridge():QObject(nullptr){}
ConfigBridge& ConfigBridge::instance(){static ConfigBridge c;return c;}
void ConfigBridge::markDirty(){}void ConfigBridge::flush(){}void ConfigBridge::onSaveTimeout(){}
void ConfigBridge::syncToRuntime(){}void ConfigBridge::syncFromRuntime(){}
namespace runtime::aim_loop {int activeTargetHotkey(){return -1;}}
namespace depth {
void configure(const control::WorldSettings&,const std::string&,bool){}
std::shared_ptr<const control::DepthFrame> latest(){return {};}
Status status(){return {};}
}
namespace AutoCapture {void reset_session_counter(){}}
namespace lua_scripts {
int starts=0,stops=0;bool active=false;
void restart(){++starts;active=true;}void stop(){++stops;active=false;}
Status status(){Status s;s.running=active;s.message=active?"Lua 5.1 运行中 · 等待事件":"Lua 已停止";s.log={"脚本已启动，F12 停止"};return s;}
}
void require(bool v,const char* s){if(!v){std::cerr<<"FAIL: "<<s<<'\n';std::exit(1);}}
template<class T>T* widget(QWidget& page,const char* name){auto* p=page.findChild<T*>(name);require(p!=nullptr,name);return p;}
int main(int argc,char** argv){
    QApplication app(argc,argv);QTemporaryDir temp;require(temp.isValid(),"temp directory");
    const int id=QFontDatabase::addApplicationFont(QString::fromLocal8Bit(qgetenv("WINDIR"))+"/Fonts/msyh.ttc");
    const auto fonts=QFontDatabase::applicationFontFamilies(id);if(!fonts.empty())app.setFont(QFont(fonts.front(),10));
    const QString ini=temp.filePath("world.ini");ConfigManager::instance().load(ini);
    {
        SessionPage inference;
        auto* adaptive=widget<ToggleSwitch>(inference,"adaptiveInferenceSize");
        auto* hint=widget<QLabel>(inference,"adaptiveInferenceSizeHint");
        require(!adaptive->isChecked(),"adaptive size defaults off for existing profiles");
        config.detection_resolution=640;adaptive->setChecked(true);
        require(config.adaptive_inference_size&&detector_model_changed.load()&&hint->text().contains("640 × 480"),"inference switch updates config, rectangular crop and reload request");
        for(const auto width:{416,320}){
            config.detection_resolution=width;ConfigManager::instance().notifyRuntimeReloaded();
            require(hint->text().contains(width==416?"416 × 320":"320 × 256"),"inference hint shows corrected crop dimensions");
        }
        config.detection_resolution=640;ConfigManager::instance().notifyRuntimeReloaded();
        require(config.saveConfig(ini.toStdString()),"save adaptive setting");
        adaptive->setChecked(false);require(config.loadConfig(ini.toStdString()),"reload adaptive profile");
        ConfigManager::instance().notifyRuntimeReloaded();
        require(adaptive->isChecked()&&config.adaptive_inference_size,"profile reload restores adaptive switch");
        adaptive->setChecked(false);config.detection_resolution=320;
    }
    config.class_filters.push_back({});config.class_filters.back().class_id=0;config.class_filters.back().class_name="身体";
    WorldModelPage page;page.resize(1050,900);page.show();app.processEvents();
    auto* enabled=widget<QCheckBox>(page,"worldModelEnabled");auto* mode=widget<QComboBox>(page,"worldModelMode");
    auto* fps=widget<QSpinBox>(page,"worldDepthFps");auto* width=widget<QSpinBox>(page,"worldDepthWidth");
    auto* height=widget<QSpinBox>(page,"worldDepthHeight");
    require(!enabled->isChecked()&&mode->count()==2&&!fps->isEnabled(),"old configurations start with feature off and expose two modes");
    enabled->setChecked(true);mode->setCurrentIndex(1);fps->setValue(7);width->setValue(400);height->setValue(518);
    QMetaObject::invokeMethod(width,"editingFinished",Qt::DirectConnection);
    require(config.world.enabled&&config.world.mode==1&&config.world.depthFps==7&&config.world.depthWidth==406&&config.world.depthHeight==518,"mode, FPS and both dynamic dimensions reach runtime config");
    require(fps->isEnabled(),"3D exposes depth settings");mode->setCurrentIndex(0);require(!fps->isEnabled(),"2D disables depth settings");
    auto* trainingBody=widget<QComboBox>(page,"worldTrainingBody");trainingBody->setCurrentIndex(trainingBody->findData(0));
    require(config.class_filters[0].bucket==ClassBucket::Filter&&config.world.trainingBodyClass==0,"training mapping retains deleted class for recognition without adding an aim class");
    auto* scene=static_cast<WorldSceneView*>(widget<QWidget>(page,"worldScenePreview"));
    auto* showScene=widget<QCheckBox>(page,"worldSceneEnabled");
    widget<QPushButton>(page,"worldSceneSourceCamera")->click();require(scene->isCameraView(),"return to source camera");
    widget<QPushButton>(page,"worldSceneFreeCamera")->click();require(!scene->isCameraView(),"free orbit camera");
    showScene->setChecked(false);require(!config.world.showScene&&config.world.enabled&&config.world.mode==0&&scene->isHidden(),"scene switch only hides renderer");
    showScene->setChecked(true);
    widget<QCheckBox>(page,"worldVirtualPerson")->setChecked(true);
    widget<QSpinBox>(page,"worldSmallTargetHeight")->setValue(28);
    require(config.world.inferVirtualPerson&&config.world.smallTargetHeight==28,"virtual person switch and small-target threshold reach runtime");
    auto* distanceAim=widget<QCheckBox>(page,"worldDistanceAimEnabled");
    auto* threshold=widget<QDoubleSpinBox>(page,"worldDistanceAimThreshold");
    auto* nearY=widget<QDoubleSpinBox>(page,"worldNearAimY");auto* farY=widget<QDoubleSpinBox>(page,"worldFarAimY");
    auto* bank=widget<QComboBox>(page,"worldCalibrationBank");
    auto* nearX=widget<QDoubleSpinBox>(page,"worldNearAimX");auto* farX=widget<QDoubleSpinBox>(page,"worldFarAimX");
    distanceAim->setChecked(true);threshold->setValue(20);nearY->setValue(80);farY->setValue(40);nearX->setValue(25);farX->setValue(75);
    widget<QComboBox>(page,"worldDistanceAimBank")->setCurrentIndex(1);
    require(bank->currentIndex()==1,"distance parameter selector synchronizes with calibration bank");nearY->setValue(70);farY->setValue(30);nearX->setValue(30);farX->setValue(70);
    bank->setCurrentIndex(2);nearY->setValue(60);farY->setValue(20);bank->setCurrentIndex(0);
    require(nearX->value()==25&&farX->value()==75&&config.world.nearAimX[1]==.3&&config.world.farAimX[1]==.7,"distance XY switching preserves all banks");
    require(nearY->value()==80&&farY->value()==40&&config.world.distanceAimEnabled&&config.world.distanceAimThresholdM==20,
            "distance Y editors restore the chosen bank and enable the distance rule");
    require(config.world.nearAimY==std::array<double,3>{.8,.7,.6}&&config.world.farAimY==std::array<double,3>{.4,.3,.2},
            "editing one distance bank never overwrites the other banks");
    widget<QDoubleSpinBox>(page,"worldMaxRange")->setValue(200);
    QTimer observations;
    QObject::connect(&observations,&QTimer::timeout,[]{
        std::lock_guard lock(detectionBuffer.mutex);detectionBuffer.boxes={{150,140,20,40}};
        detectionBuffer.classes={0};detectionBuffer.confidences={.9f};
        const auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        detectionBuffer.bumpVersionLocked(runtime::FrameContext{uint64_t(detectionBuffer.version+1),ns,320,320});
    });observations.start(30);
    widget<QPushButton>(page,"worldRangeCalibrate")->click();
    const auto end=std::chrono::steady_clock::now()+std::chrono::milliseconds(2300);
    while(std::chrono::steady_clock::now()<end){app.processEvents();QThread::msleep(10);}observations.stop();
    require(config.world.references[0].valid()&&config.world.references[0].meters==200&&
        std::abs(config.world.references[0].heightRatio-.125)<1e-9,"two-second calibration records measured normalized target height");
    require(config.saveConfig(ini.toStdString()),"save UI settings");config.world={};require(config.loadConfig(ini.toStdString()),"load UI settings");
    ConfigManager::instance().notifyRuntimeReloaded();require(enabled->isChecked()&&fps->value()==7&&width->value()==406,"profile reload restores controls");
    config.hotkeys.resize(2);config.hotkeys[0].name="Rifle";config.hotkeys[1].name="Sniper";
    {HeadBodyFusionPage fusion;auto* key=widget<QComboBox>(fusion,"fusionHotkey");auto* permission=widget<QCheckBox>(fusion,"fusionHotkeyEnabled");
        require(key->count()==2&&permission->isChecked(),"fusion shows all hotkey permissions");
        permission->setChecked(false);require(!config.hotkeys[0].head_body_fusion_enabled&&config.hotkeys[1].head_body_fusion_enabled,"fusion permission changes only selected profile");
        key->setCurrentIndex(1);require(permission->isChecked(),"second fusion permission stays independent");
        key->setCurrentIndex(0);require(!permission->isChecked(),"first fusion permission restores");
    }
    auto* distanceClasses=widget<QListWidget>(page,"worldDistanceAimClasses");
    require(distanceClasses->count()>0,"distance rules list model classes");
    const int distanceId=distanceClasses->item(0)->data(Qt::UserRole).toInt();
    distanceClasses->item(0)->setCheckState(Qt::Unchecked);
    require(!config.world.distanceAimForClass(distanceId),"distance class opt-out reaches runtime");
    config.auto_capture_force_keys={"LeftMouseButton","X2MouseButton"};
    AutoCapturePage capture;
    auto* forceKeys=widget<QListWidget>(capture,"autoCaptureForceKeys");
    require(forceKeys->item(0)->text()==QStringLiteral("鼠标左键")&&forceKeys->item(0)->checkState()==Qt::Checked,"left mouse capture restores as a labelled selection");
    forceKeys->item(0)->setCheckState(Qt::Unchecked);
    require(std::find(config.auto_capture_force_keys.begin(),config.auto_capture_force_keys.end(),"LeftMouseButton")==config.auto_capture_force_keys.end(),"unchecking left mouse removes only that binding");
    forceKeys->item(0)->setCheckState(Qt::Checked);
    require(config.saveConfig(ini.toStdString()),"save new selection settings");Config selections;require(selections.loadConfig(ini.toStdString()),"reload selection settings");
    require(!selections.hotkeys[0].head_body_fusion_enabled&&selections.hotkeys[1].head_body_fusion_enabled&&!selections.world.distanceAimForClass(distanceId),"fusion and distance class settings persist");
    require(std::find(selections.auto_capture_force_keys.begin(),selections.auto_capture_force_keys.end(),"LeftMouseButton")!=selections.auto_capture_force_keys.end(),"left capture key survives save/reopen");

    auto* aimOnly=widget<ToggleSwitch>(capture,"autoCaptureAimOnly");auto* format=widget<QComboBox>(capture,"autoCaptureImageFormat");
    auto* quality=widget<QSpinBox>(capture,"autoCaptureImageQuality");
    aimOnly->setChecked(true);format->setCurrentIndex(format->findData("png"));
    require(config.auto_capture_aim_only&&config.auto_capture_format=="png"&&!quality->isEnabled(),"capture aim gate and lossless format reach runtime");
    format->setCurrentIndex(format->findData("jpg"));quality->setValue(96);
    require(config.auto_capture_quality==96&&quality->isEnabled(),"lossy quality reaches runtime");
    AutoFlashPage flash;auto* flashMode=widget<QComboBox>(flash,"autoFlashMode");auto* flashValue=widget<QDoubleSpinBox>(flash,"autoFlashArea");
    flashValue->setValue(8.5);flashMode->setCurrentIndex(1);flashValue->setValue(250);
    require(config.auto_flash_mode==1&&config.auto_flash_distance_meters==250&&config.auto_flash_area_percent==8.5&&flashValue->suffix().contains('m'),"distance flash mode has separate metre setting");
    flashMode->setCurrentIndex(0);require(flashValue->value()==8.5,"area mode value is preserved when switching back");
    widget<ToggleSwitch>(capture,"autoCaptureProfileSubdir")->setChecked(false);
    require(!config.auto_capture_profile_subdir,"capture folder mode is editable");
    auto* excluded=widget<QListWidget>(capture,"autoCaptureExcludedClasses");
    if(excluded->count()>0){excluded->item(0)->setCheckState(Qt::Checked);require(!config.auto_capture_excluded_classes.empty(),"capture exclusion checkbox writes class ID");}
    SessionPage previewSession;
    widget<ToggleSwitch>(previewSession,"showDeadzone")->setChecked(true);widget<ToggleSwitch>(previewSession,"showPercentDeadzone")->setChecked(true);
    require(config.show_deadzone&&config.show_percent_deadzone,"preview deadzone toggles write config");
    AimRegionEditor regions;bool regionChanged=false;std::vector<control::AimRegion> edited;
    regions.onChanged=[&](bool on,const auto& value){regionChanged=on;edited=value;};
    widget<QCheckBox>(regions,"aimRegionsEnabled")->setChecked(true);widget<QPushButton>(regions,"aimRegionAdd")->click();
    require(regionChanged&&edited.size()==6,"visual region editor publishes weighted regions");
    auto* regionTable=widget<QTableWidget>(regions,"aimRegionsTable");static_cast<QDoubleSpinBox*>(regionTable->cellWidget(0,3))->setValue(75);
    require(edited[0].weight==75,"region weight edits reach controller settings callback");
    if(argc>1){
        QFile style(QString::fromLocal8Bit(argv[1])+"/style/theme.qss");if(style.open(QIODevice::ReadOnly))app.setStyleSheet(QString::fromUtf8(style.readAll()));
    }
    app.processEvents();const QString output=argc>2?QString::fromLocal8Bit(argv[2]):QDir::currentPath();
    require(QDir().mkpath(output),"UI artifact directory exists");
    {HeadBodyFusionPage fusion;fusion.resize(1000,600);fusion.show();app.processEvents();require(fusion.grab().save(output+"/nov8-fusion.png"),"fusion screenshot");}
    capture.resize(1000,800);capture.show();app.processEvents();capture.findChild<QScrollArea*>()->ensureWidgetVisible(forceKeys,20,30);app.processEvents();
    require(capture.grab().save(output+"/nov8-capture-keys.png"),"capture key picker screenshot");

    HotkeyProfile regionProfile;regionProfile.name="class region regression";regionProfile.aim_classes={{0,.5f,.5f,0,.5f,.5f},{1,.5f,.5f,0,.5f,.5f}};
    regionProfile.ctl_regions_enabled=true;regionProfile.ctl_regions={{.5,.9,.05,1}};config.hotkeys={regionProfile};
    config.class_filters={{0,u8"头部",ClassBucket::Aim},{1,u8"身体",ClassBucket::Aim}};
    QTimer::singleShot(0,[&]{auto* dialog=qobject_cast<QDialog*>(QApplication::activeModalWidget());require(dialog!=nullptr,"class region modal opens");
        auto* head=widget<QComboBox>(*dialog,"aimRegionHeadClass");auto* body=widget<QComboBox>(*dialog,"aimRegionBodyClass");
        auto* role=widget<QTabBar>(*dialog,"aimRegionRole");
        require(head->count()==3&&body->count()==3,"head and body each select a model class");
        head->setCurrentIndex(head->findData(0));body->setCurrentIndex(body->findData(1));role->setCurrentIndex(0);
        require(config.hotkeys[0].ctl_region_head_class==0&&config.hotkeys[0].ctl_region_body_class==1&&config.hotkeys[0].ctl_region_class_mode,"separate role selectors reach runtime config");
        require(widget<QWidget>(*dialog,"aimRegionCanvas")->property("headOnly").toBool(),"head class only exposes head canvas");
        require(config.hotkeys[0].aim_classes[0].regions_override&&config.hotkeys[0].aim_classes[0].regions[0].radius==0&&config.hotkeys[0].aim_classes[0].regions[0].y==.5,"new head role defaults to center");
        widget<QPushButton>(*dialog,"aimRegionCenter")->click();dialog->grab().save(output+"/head-aim-regions.png");
        role->setCurrentIndex(1);require(!widget<QWidget>(*dialog,"aimRegionCanvas")->property("headOnly").toBool(),"body canvas includes full person and head");
        auto* table=widget<QTableWidget>(*dialog,"aimRegionsTable");static_cast<QDoubleSpinBox*>(table->cellWidget(0,1))->setValue(.95);
        require(config.hotkeys[0].aim_classes[1].regions[0].y==.95&&config.hotkeys[0].aim_classes[0].regions[0].y==.5&&config.hotkeys[0].ctl_regions[0].y==.9,"body can place a head-height region without changing head-class center or old defaults");
        widget<QSpinBox>(*dialog,"aimRegionSwitchDelay")->setValue(500);widget<QDoubleSpinBox>(*dialog,"aimRegionSwitchSpeed")->setValue(60);
        require(config.hotkeys[0].ctl_region_switch_delay_ms==500&&config.hotkeys[0].ctl_region_switch_speed_percent==60,"region timing controls update current hotkey");
        dialog->grab().save(output+"/class-aim-regions.png");dialog->accept();
    });
    showAimRegionSettings(nullptr,0);
    {
        config.detection_resolution=640;runtime::setAdaptiveInferenceSize(config,true);
        SessionPage inference;inference.resize(1000,800);inference.show();app.processEvents();inference.grab().save(output+"/adaptive-inference.png");
        runtime::setAdaptiveInferenceSize(config,false);config.detection_resolution=320;
    }
    page.grab().save(output+"/world-model-top.png");
    const auto now=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    control::WorldView demo;demo.timeUs=now;demo.mode=0;demo.lockedId=2;demo.previousTargetId=1;demo.switchedUs=now;demo.challengerId=3;demo.confirmRemainingMs=150;
    for(int i=0;i<3;++i){control::WorldTarget t;t.id=i+1;t.observed=i!=0;t.lastSeenUs=now;t.box={70.+i*70.,120,25,60};t.rangeMeters=90+i*45;t.inferredPerson=i==2;demo.targets.push_back(t);}
    demo.reason="挑战者确认 / 转火状态示例";runtime::publishWorldView(demo);
    QThread::msleep(100);app.processEvents();
    scene->setScene(demo,config.world,false,320,320);
    page.findChild<QScrollArea*>()->verticalScrollBar()->setValue(10000);app.processEvents();page.grab().save(output+"/world-model-bottom.png");
    scene->setCameraView(true);app.processEvents();page.grab().save(output+"/world-model-camera.png");
    auto perception=demo;perception.targets.clear();perception.cameraMotion.valid=true;perception.previousTargetId=-1;
    for(int i=0;i<7;++i){
        control::WorldTarget t;t.id=i+1;t.observed=i!=5;t.lastSeenUs=now-(i==5?90000:0);
        t.box={double(25+i*42),95,20,60};t.projectedBox=t.box;
        t.rangeMeters=60+(i%3)*35;t.inferredPerson=i==6;perception.targets.push_back(t);
    }
    WorldSceneView gallery;gallery.resize(1000,600);gallery.setScene(perception,config.world,false,320,320);
    gallery.grab().save(output+"/world-perception-preview.png");
    capture.resize(1050,900);capture.show();app.processEvents();capture.grab().save(output+"/auto-capture-top.png");
    capture.findChild<QScrollArea*>()->verticalScrollBar()->setValue(10000);app.processEvents();capture.grab().save(output+"/auto-capture-output.png");
    regions.resize(940,560);regions.show();app.processEvents();regions.grab().save(output+"/aim-regions.png");
    AimPointMotionEditor motion;int changedMode=-1;double changedSpeed=0;int callbacks=0;
    motion.onChanged=[&](int mode,double speed){changedMode=mode;changedSpeed=speed;++callbacks;};
    auto* motionMode=widget<QComboBox>(motion,"aimPointMotionMode");auto* motionSpeed=widget<QDoubleSpinBox>(motion,"aimPointMotionSpeed");
    require(motionMode->count()==4&&motionMode->currentIndex()==0&&!motionSpeed->isEnabled(),"motion UI defaults off and exposes Y/X/XY");
    motionMode->setCurrentIndex(1);motionSpeed->setValue(65);
    require(changedMode==1&&changedSpeed==65&&motionSpeed->isEnabled(),"motion UI publishes mode and speed edits");
    const int beforeLoad=callbacks;motion.load(3,47.5);
    require(motionMode->currentIndex()==3&&motionSpeed->value()==47.5&&callbacks==beforeLoad,"profile reload restores motion controls without writing back");
    motionMode->setCurrentIndex(0);require(!motionSpeed->isEnabled(),"off mode disables speed editing");
    motion.load(3,25);motion.resize(780,160);motion.show();app.processEvents();motion.grab().save(output+"/aim-point-motion.png");
    flashMode->setCurrentIndex(1);flash.resize(1000,800);flash.show();app.processEvents();flash.grab().save(output+"/auto-flash-distance.png");
    LuaPage lua;auto* source=widget<QPlainTextEdit>(lua,"luaSource");
    source->setPlainText("function OnEvent(e,a) this is invalid ! end");widget<QPushButton>(lua,"luaApply")->click();
    require(!config.lua_enabled&&lua_scripts::starts==0,"invalid Lua cannot replace/run the configured script");
    const QString script="-- 中文脚本\nEnablePrimaryMouseButtonEvents(true)\nfunction OnEvent(e,a)\n OutputLogMessage('event %s %d',e,a)\nend\n";
    source->setPlainText(script);widget<QPushButton>(lua,"luaApply")->click();
    require(config.lua_enabled&&config.lua_script==script.toStdString()&&lua_scripts::starts==1,"Lua editor saves validated UTF-8 source and explicitly starts runtime");
    require(config.lua_scripts.size()==1&&config.lua_scripts[0].source==script.toStdString(),"single editor script is saved in library");
    config.lua_scripts.push_back({"second",u8"第二个","function OnEvent(e,a) end"});
    ConfigManager::instance().notifyRuntimeReloaded();
    auto* library=widget<QComboBox>(lua,"luaScripts");require(library->count()==2,"Lua page lists all saved scripts");
    library->setCurrentIndex(1);
    require(config.lua_active_script=="second"&&!config.lua_enabled&&!lua_scripts::active&&source->toPlainText()=="function OnEvent(e,a) end","selecting another script stops old runtime and loads selected source");
    source->setPlainText("-- saved draft\nfunction OnEvent(e,a) end");widget<QPushButton>(lua,"luaSave")->click();
    require(config.lua_scripts.size()==2&&config.lua_scripts[1].source==source->toPlainText().toStdString()&&!config.lua_enabled,"save updates selected script without running it");
    widget<QPushButton>(lua,"luaApply")->click();require(config.lua_enabled&&lua_scripts::starts==2,"only selected script starts");
    source->setPlainText(QString(1024*1024+1,'x'));widget<QPushButton>(lua,"luaStop")->click();
    require(!config.lua_enabled&&!lua_scripts::active,"oversized unsaved draft cannot prevent stop and key release");
    source->setPlainText(QString::fromStdString(config.lua_script));widget<QPushButton>(lua,"luaApply")->click();
    require(config.lua_enabled&&lua_scripts::starts==3,"saved selected script can run after stop without saving invalid draft");
    const auto firstImport=temp.filePath(QStringLiteral("导入一.lua")),secondImport=temp.filePath("import-two.lua");
    {QFile file(firstImport);require(file.open(QIODevice::WriteOnly),"create first Lua fixture");file.write(QByteArray::fromHex("efbbbf")+QByteArray("-- BOM\nfunction OnEvent(e,a) end"));}
    {QFile file(secondImport);require(file.open(QIODevice::WriteOnly),"create second Lua fixture");file.write("-- second\nfunction OnEvent(e,a) end");}
    require(QMetaObject::invokeMethod(&lua,"importFiles",Qt::DirectConnection,Q_ARG(QStringList,(QStringList{firstImport,secondImport}))),"multi-import action is callable");
    require(config.lua_scripts.size()==4&&library->count()==4&&!config.lua_enabled&&!lua_scripts::active,"multi-import saves all files and stops current script");
    require(config.lua_scripts[2].source=="-- BOM\nfunction OnEvent(e,a) end"&&config.lua_scripts[2].name==QStringLiteral("导入一").toStdString(),"import removes BOM and preserves Unicode file name");
    require(config.saveConfig(ini.toStdString()),"save imported library");Config imported;require(imported.loadConfig(ini.toStdString())&&imported.lua_scripts.size()==4&&imported.lua_active_script==config.lua_active_script,"all imports and selection survive reload");
    lua.resize(1050,900);lua.show();app.processEvents();lua.grab().save(output+"/lua-editor.png");
    widget<QPushButton>(lua,"luaStop")->click();require(!config.lua_enabled&&lua_scripts::stops>0,"Lua stop disables configuration and releases runtime");
    auto crowded=demo;crowded.targets.clear();
    for(int i=0;i<20;++i){control::WorldTarget t;t.id=i;t.observed=true;t.lastSeenUs=now;t.box={double(i%5)*55+15,80,20,60};t.rangeMeters=50+(i/5)*40;crowded.targets.push_back(t);}
    WorldSceneView benchmark;benchmark.resize(900,340);benchmark.setScene(crowded,config.world,false,320,320);
    QImage buffer(benchmark.size(),QImage::Format_ARGB32_Premultiplied);QElapsedTimer renderTime;renderTime.start();
    for(int i=0;i<100;++i)benchmark.render(&buffer);
    std::cout<<"3D scene software renderer, 20 entities: "<<renderTime.nsecsElapsed()/100000000.0<<" ms/frame\n";
    {
        config.hotkeys.resize(1); AimpointRecoilPage recoil;recoil.resize(900,530);recoil.show();app.processEvents();
        require(!recoil.findChild<QCheckBox*>("recoilResetOnTarget"),"recoil playback is independent of target arrival");
        require(widget<QCheckBox>(recoil,"ballisticEnabled")->isEnabled(),"global recoil controls are available");
        require(recoil.grab().save(output+"/recoil-triggers.png"),"recoil UI render");
        TopNavBar nav;nav.setPrimaryItems({QStringLiteral("总览"),QStringLiteral("推理"),QStringLiteral("设备"),QStringLiteral("瞄准"),QStringLiteral("诊断")});
        nav.setProfiles({QStringLiteral("默认")},QStringLiteral("默认"));nav.setAutoSaveEnabled(false);nav.resize(960,60);nav.show();app.processEvents();
        auto* automatic=widget<QCheckBox>(nav,"configurationAutoSave");require(!automatic->isChecked(),"manual-save state is visible in navigation");
        require(widget<QPushButton>(nav,"saveBtn")->geometry().right()<=nav.width(),"save controls fit in the navigation row");
        require(nav.grab().save(output+"/manual-save-navigation.png"),"manual-save navigation render");
        auto* scroll=page.findChild<QScrollArea*>();scroll->ensureWidgetVisible(distanceAim,20,120);app.processEvents();require(page.grab().save(output+"/distance-y-settings.png"),"distance Y UI render");
    }
    std::cout<<"PASS UI modes, FPS, sizes, calibration, camera/scene switch and capture encoding controls\n";
}
