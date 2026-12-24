#include "config/config.h"
#include "control/recovered_aim_controller.h"
#include "observed-prediction/reference/recovered_aim_controller.h"
#include "runtime/prediction_scope.h"
#include "widgets/AimControllerFile.h"
#include "pages/PredictionPage.h"
#include "config/ConfigManager.h"
#include "config/config_bridge.h"
#include "remote/LanTuningServer.h"
#include "style/Theme.h"
#include "detector/detection_buffer.h"
#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFontDatabase>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QDir>
#include <QEventLoop>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QTimer>
#include <QJsonArray>
#include <QTemporaryDir>
#include <iostream>
#include <set>
#include <mutex>
Config config;std::recursive_mutex configMutex;
DetectionBuffer detectionBuffer;
int samplingAimHotkey=-1;
namespace runtime::aim_loop {int activeTargetHotkey(){return samplingAimHotkey;}}
int publications=0,checks=0;
// UI-only harness: publication is counted; no device, account or profile IO.
ConfigManager::ConfigManager():QObject(nullptr){}
ConfigManager& ConfigManager::instance(){static ConfigManager value;return value;}
ConfigBridge::ConfigBridge():QObject(nullptr){}
ConfigBridge& ConfigBridge::instance(){static ConfigBridge value;return value;}
void ConfigBridge::markDirty(){++publications;}
void ConfigBridge::onSaveTimeout(){}
void ConfigBridge::syncFromRuntime(){}
void ConfigManager::notifyRuntimeReloaded(){emit configLoaded();}
namespace runtime_config {void publish(){++publications;}}
void check(bool ok,const char* why){++checks;if(!ok){std::cerr<<"FAIL "<<why<<'\n';std::exit(1);}}
void near(double a,double b,const char* why,double tolerance=1e-9){check(std::isfinite(a)&&std::isfinite(b)&&std::abs(a-b)<=tolerance,why);}
template<class A,class B>void same(const A& a,const B& b){
    check(a.hasTarget==b.hasTarget&&a.targetId==b.targetId&&a.counts.x==b.counts.x&&a.counts.y==b.counts.y,"baseline target and counts");
#define V(name) near(a.name.x,b.name.x,#name " X");near(a.name.y,b.name.y,#name " Y")
    V(anchor);V(controlAnchor);V(filteredCenter);V(trackedVelocity);V(error);V(followMotion);V(derivativeRaw);
#undef V
    near(a.leadApplied,b.leadApplied,"baseline lead");near(a.leadRequested,b.leadRequested,"baseline requested");near(a.leadLimit,b.leadLimit,"baseline limit");
}
void parity(){
    int steps=0;
    // IDs 0/3 are retired by the user; their old numerical assertions remain
    // in the pre-change snapshot. Validate the two remaining runtime paths.
    for(int mode:{1,2})for(float strength:{0.f,.35f,1.f,5.f})for(bool world:{false,true}){
        if(mode==1&&strength>1)continue;
        control::ControllerConfig cfg;observed_prediction_reference::ControllerConfig rc;
        cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=rc.frameWidth=rc.frameHeight=rc.fovWidth=rc.fovHeight=640;
        cfg.buckets.byClassId={control::Bucket::Aim};rc.buckets.byClassId={observed_prediction_reference::Bucket::Aim};cfg.world.enabled=rc.world.enabled=world;
        control::RecoveredPidConfig p;observed_prediction_reference::RecoveredPidConfig rp;
        p.algorithm=rp.algorithm=mode;p.leadHalfBox=rp.leadHalfBox=strength;p.followX=rp.followX=.3f;p.feedforwardX=rp.feedforwardX=.025f;
        p.motionDelayMs=rp.motionDelayMs=10;
        control::RecoveredAimController c;observed_prediction_reference::RecoveredAimController r;c.setConfig(cfg,p);r.setConfig(rc,rp);
        for(int k=0;k<450;++k){control::ControlInput in;observed_prediction_reference::ControlInput ri;
            in.cross={320,320};ri.cross={320,320};in.dtSec=in.trackingDtSec=ri.dtSec=ri.trackingDtSec=.005;
            in.nowUs=in.observationTimeUs=ri.nowUs=ri.observationTimeUs=1000000+k*5000;
            in.frameIndex=in.captureSequence=ri.frameIndex=ri.captureSequence=k+1;in.detectionFrameFresh=ri.detectionFrameFresh=true;
            in.motionEventSum={std::sin(k*.3),.2*std::cos(k*.1)};ri.motionEventSum={in.motionEventSum.x,in.motionEventSum.y};
            in.pendingMotionPx={.1,.2};ri.pendingMotionPx={.1,.2};
            if(k<170||k>172){const double x=300+25*std::sin(k*.03);
                in.candidates={{{x,260,24,70},0,.99}};ri.candidates={{{x,260,24,70},0,.99}};}
            same(c.update(in),r.update(ri));++steps;
        }
    }
    std::cout<<"PASS "<<steps<<" full-control exact baseline steps: observed <=1 and classic ID2\n";
}
void selector(){
    runtime::PredictionScopeSampler sampler;std::set<std::string> down;
    auto press=[&](const std::string& key){return down.contains(key);};
    check(sampler.sample(press)==-1,"no selection without key");
    const char* keys[]{"F1","F2","F3","F4","F6","F8"};
    for(int i=0;i<6;++i){down={keys[i]};check(sampler.sample(press)==i,"F mapping");check(sampler.sample(press)==-1,"hold does not repeat");
        down.clear();check(sampler.sample(press)==-1,"release keeps choice");down={keys[i]};check(sampler.sample(press)==i,"repeat selects same choice");down.clear();sampler.sample(press);}
    down={"F2","F8"};check(sampler.sample(press)==1,"simultaneous selection has stable order");
}
void properties(){
    using namespace control;
    for(int fps:{60,120,240,480}){
        ObservedPrediction pred;RecoveredPidConfig p;p.algorithm=1;p.leadHalfBox=3;p.prediction.y.fill(2);
        ObservedPrediction::Result result;
        for(int k=0;k<fps*3;++k)result=pred.update({300,250,24,64},{312,282},{100./fps,50./fps},{100,50},{1,1},1./fps,p,0,false,false,true,640);
        const auto unit=[](double v,double b){return b*v/std::hypot(v,std::max(1.,b/.040));};
        near(result.applied.x,3*unit(100,12),"steady X gain retained",.01);near(result.applied.y,2*unit(50,32),"independent Y forecast",.01);
        p.prediction.mode=0;result=pred.update({300,250,24,64},{312,282},{100./fps,50./fps},{100,50},{1,1},1./fps,p,0,false,false,true,640);
        near(result.applied.x,0,"disable X");near(result.applied.y,0,"disable Y");
        p.prediction.mode=2;result=pred.update({300,250,24,64},{312,282},{100./fps,50./fps},{100,50},{1,1},1./fps,p,0,false,false,true,640);near(result.applied.x,0,"exclude 1x");
        p.prediction.mode=1;p.prediction.trigger=1;result=pred.update({300,250,24,64},{312,282},{100./fps,50./fps},{100,50},{1,1},1./fps,p,1,false,true,true,640);near(result.applied.x,0,"ADS gate");
        p.prediction.trigger=0;p.maskY=true;result=pred.update({300,250,24,64},{312,282},{100./fps,50./fps},{100,50},{1,1},1./fps,p,1,true,true,true,640);near(result.applied.y,0,"Y mask");
    }
    for(int scope=0;scope<6;++scope){
        ObservedPrediction pred;RecoveredPidConfig p;p.prediction.x.fill(2);p.prediction.nearReduction=60;p.prediction.nearSize[scope]=20;p.prediction.farSize[scope]=5;
        auto r=pred.update({300,250,24,128},{312,314},{},{100,0},{1,1},.01,p,scope,false,false,true,640);
        near(r.distanceFactor,.4,"near reduction only");near(r.strength.x,.8,"near effective gain");
        p.prediction.nearSize[scope]=0;r=pred.update({300,250,24,128},{312,314},{},{100,0},{1,1},.01,p,scope,false,false,true,640);
        near(r.distanceFactor,1,"missing calibration preserves base strength");
    }
    ObservedPrediction sameImage;RecoveredPidConfig p;p.leadHalfBox=3;
    ObservedPrediction::Result a;
    for(int i=0;i<100;++i)a=sameImage.update({300,250,24,64},{312,282},{1,0},{100,0},{1,1},.01,p,0,false,false,true,640,1000000+i*10000);
    for(int i=0;i<20;++i){const auto b=sameImage.update({350,250,24,64},{362,282},{100,0},{500,0},{1,1},.01,p,0,false,false,true,640,1990000);
        check(b.samples==a.samples,"duplicate cannot extend observation history");near(b.trend.x,a.trend.x,"duplicate cannot change motion model");}
}
void gaps(){
    using namespace control;
    ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;cfg.buckets.byClassId={Bucket::Aim,Bucket::Aim};
    RecoveredPidConfig p;p.algorithm=1;p.leadHalfBox=3;p.kiX=p.kdX=0;
    RecoveredAimController c;c.setConfig(cfg,p);int64_t stamp=1000000;
    auto frame=[&](bool visible,int cls=0){ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=.01;in.nowUs=in.observationTimeUs=stamp+=10000;
        in.detectionFrameFresh=true;in.motionEventSum={1/p.motionPixelsPerCountX,0};if(visible)in.candidates={{{300,280,24,64},cls,.99}};return c.update(in);};
    ControlOutput out;for(int i=0;i<200;++i)out=frame(true);const auto before=out;
    for(int i=0;i<3;++i){out=frame(false);check(!out.hasTarget&&out.counts.x==0,"missing frames pause output");}
    out=frame(true);check(out.targetId==before.targetId,"same tracker identity resumes");check(out.leadApplied>before.leadApplied*.4,"extra lead survives brief same-identity gap");
    for(int i=0;i<20;++i){out=frame(true,1);if(out.hasTarget)break;}check(out.hasTarget&&out.targetClassId==1,"actual part switch");
    near(out.leadApplied,0,"part switch clears prediction");
    for(int i=0;i<200;++i)out=frame(true,1);
    for(int i=0;i<15;++i)frame(false,1);
    out=frame(true,1);near(out.leadApplied,0,"long gap clears prediction");
}
void persistence(const QTemporaryDir& temp){
    Config source;source.hotkeys.resize(1);auto& h=source.hotkeys[0];h.name="prediction";
    for(int bank=0;bank<3;++bank){auto& saved=h.pid_parameters[bank];saved.seed(hotkey_pid::active(h,bank));
        for(int mode=0;mode<4;++mode){auto& p=saved.algorithms[mode];p.prediction.smoothing=float(20+bank+mode);p.prediction.response=float(70-bank-mode);
            for(int i=0;i<6;++i){p.prediction.x[i]=float(.5+.2*i+.1*bank+.05*mode);p.prediction.y[i]=float(.1*i+.1*bank);p.prediction.nearSize[i]=float(20+i);p.prediction.farSize[i]=float(3+i);}}
        hotkey_pid::active(h,bank)=saved.algorithms[1];
    }
    const auto verify=[&](const HotkeyProfile& got){for(int b=0;b<3;++b){const auto a=hotkey_pid::snapshot(h,b),c=hotkey_pid::snapshot(got,b);
        for(int m=0;m<4;++m)control::predictionFields(a.algorithms[m].prediction,[&](const std::string& name,float value,double,double){
            float actual=0;control::predictionFields(c.algorithms[m].prediction,[&](const std::string& key,float v,double,double){if(key==name)actual=v;});
            if(std::abs(value-actual)>1e-6)std::cerr<<"PERSIST bank="<<b<<" mode="<<m<<" field="<<name<<" expected="<<value<<" actual="<<actual<<'\n';
            near(value,actual,"all 12 banks and six scopes",1e-6);
        });}};
    const auto ini=temp.filePath("prediction.ini");check(source.saveConfig(ini.toStdString()),"save INI");Config loaded;check(loaded.loadConfig(ini.toStdString()),"load INI");verify(loaded.hotkeys[0]);
    QString error;const auto json=temp.filePath("prediction.json");check(aim_controller_file::save(json,h,error),"save JSON");HotkeyProfile imported;
    check(aim_controller_file::load(json,imported,error),"load JSON");verify(imported);
    {QFile f(ini);check(f.open(QIODevice::WriteOnly),"legacy fixture");f.write("[hotkey.0]\nname=legacy\nrecovered_pid_algorithm=1\nrecovered_pid_lead_half_box=2.5\n");}
    check(loaded.loadConfig(ini.toStdString()),"old INI loads");check(loaded.hotkeys[0].recovered_pid.prediction.x[0]==-1,"old horizontal strength inherited");near(loaded.hotkeys[0].recovered_pid.prediction.y[0],0,"old Y stays off");
    QFile f(json);check(f.open(QIODevice::ReadOnly),"read JSON");auto object=QJsonDocument::fromJson(f.readAll()).object();f.close();
    auto bank=object["default"].toObject();auto forecast=bank["prediction"].toObject();forecast["x_1"]=-.5;bank["prediction"]=forecast;object["default"]=bank;
    check(f.open(QIODevice::WriteOnly),"write invalid JSON");f.write(QJsonDocument(object).toJson());f.close();
    check(!aim_controller_file::load(json,imported,error),"invalid prediction rejected atomically");
}
void ui(QApplication& app,const QString& image){
    config=Config{};config.hotkeys.resize(2);config.hotkeys[0].name="Rifle";config.hotkeys[1].name="Sniper";
    for(auto& h:config.hotkeys)for(int b=0;b<3;++b){hotkey_pid::active(h,b).algorithm=1;hotkey_pid::active(h,b).leadHalfBox=float(1+b);}
    PredictionPage page;page.resize(850,1050);page.show();app.processEvents();
    auto* bank=page.findChild<QComboBox*>("predictionBank");auto* x=page.findChild<QDoubleSpinBox*>("predictionX6");
    x->setValue(100);near(config.hotkeys[0].recovered_pid.prediction.x[4],100,"UI X commits");check(publications>0,"UI publishes edits");
    page.findChild<QDoubleSpinBox*>("predictionY6")->setValue(65);near(config.hotkeys[0].recovered_pid.prediction.y[4],65,"UI Y independent",1e-6);
    page.findChild<QPushButton*>("predictionSelect6")->click();check(runtime::g_predictionScope.load()==4,"page scope selection");
    check(page.findChild<QPushButton*>("predictionSelect6")->isChecked(),"selected scope visible");
    bank->setCurrentIndex(1);near(x->value(),2,"second bank inherits its own strength");x->setValue(3.25);near(config.hotkeys[0].recovered_secondary_pid.prediction.x[4],3.25,"second bank independent");
    bank->setCurrentIndex(0);near(x->value(),100,"switch restores first bank");
    page.findChild<QComboBox*>("predictionProfile")->setCurrentIndex(1);near(x->value(),1,"profile isolated");
    page.findChild<QComboBox*>("predictionProfile")->setCurrentIndex(0);
    check(page.grab().save(image),"actual prediction page renders");page.close();
}
void lan(const QTemporaryDir& temp){
    const auto cwd=QDir::currentPath();check(QDir::setCurrent(temp.path()),"isolated LAN profile directory");
    LanTuningServer server;QString error;int port=42100;
    while(port<42200&&!server.start(quint16(port),error))++port;
    check(server.running(),"LAN test server starts");
    const QUrl address(server.urls().last());const auto token=address.fragment().toUtf8();
    QNetworkAccessManager client;
    auto request=[&](const QString& path,const QJsonObject* body,int expected){
        QUrl url=address;url.setFragment({});url.setPath(path);QNetworkRequest req(url);
        req.setRawHeader("Authorization","Bearer "+token);req.setHeader(QNetworkRequest::ContentTypeHeader,"application/json");
        auto* reply=body?client.post(req,QJsonDocument(*body).toJson(QJsonDocument::Compact)):client.get(req);
        QEventLoop loop;QTimer timer;timer.setSingleShot(true);
        QObject::connect(reply,&QNetworkReply::finished,&loop,&QEventLoop::quit);QObject::connect(&timer,&QTimer::timeout,&loop,&QEventLoop::quit);
        timer.start(3000);loop.exec();
        check(reply->isFinished(),"LAN loopback response completes");check(reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()==expected,"LAN response status");
        const auto object=QJsonDocument::fromJson(reply->readAll()).object();reply->deleteLater();return object;
    };
    auto state=request("/api/state",nullptr,200);int count=0;
    for(const auto& entry:state["scopes"].toArray())if(entry.toObject()["id"]=="hotkey:0")
        for(const auto& field:entry.toObject()["fields"].toArray()){
            const auto key=field.toObject()["key"].toString();
            if(key.contains("prediction.x_")||key.contains("prediction.y_"))++count;
            if(key.endsWith(".algorithm")){
                const auto options=field.toObject()["options"].toArray();
                check(options.size()==2&&options.contains(QStringLiteral("经典 PID"))&&options.contains(QStringLiteral("观测 PID")),"LAN only exposes remaining algorithms");
            }
        }
    check(count==36,"LAN exposes six XY settings in all three banks");
    QJsonObject patch{{"scope","hotkey:0"},{"revision",state["revision"]},{"changes",QJsonObject{{"main.prediction.x_6",100.0},{"main.prediction.y_6",65.0},{"secondary.prediction.x_2",25.0}}}};
    state=request("/api/apply",&patch,200);
    near(config.hotkeys[0].recovered_pid.prediction.x[4],100,"LAN X applied");near(config.hotkeys[0].recovered_pid.prediction.y[4],65,"LAN Y applied");near(config.hotkeys[0].recovered_secondary_pid.prediction.x[1],25,"LAN secondary bank applied");
    QEventLoop pause;QTimer::singleShot(160,&pause,&QEventLoop::quit);pause.exec();
    patch["revision"]=state["revision"];patch["changes"]=QJsonObject{{"main.prediction.x_6",101.0},{"main.prediction.y_6",1.5}};
    request("/api/apply",&patch,400);near(config.hotkeys[0].recovered_pid.prediction.y[4],65,"invalid LAN batch cannot partially apply");
    Config reopened;check(reopened.loadConfig(temp.filePath("config.ini").toStdString()),"LAN saved profile reopens");near(reopened.hotkeys[0].recovered_pid.prediction.x[4],100,"LAN save includes forecast values");
    server.stop();check(QDir::setCurrent(cwd),"restore working directory");
}
int main(int argc,char** argv){
    QApplication app(argc,argv);QTemporaryDir temp;check(temp.isValid(),"temporary directory");
    QSettings::setPath(QSettings::IniFormat,QSettings::UserScope,temp.path());
    ApotheosisTheme::apply(app);
    if(argc>2){QFile sheet(QString::fromLocal8Bit(argv[2]));check(sheet.open(QIODevice::ReadOnly),"read existing application theme");app.setStyleSheet(QString::fromUtf8(sheet.readAll()));}
    const auto id=QFontDatabase::addApplicationFont(QString::fromLocal8Bit(qgetenv("WINDIR"))+"/Fonts/msyh.ttc");
    const auto fonts=QFontDatabase::applicationFontFamilies(id);if(!fonts.isEmpty())app.setFont(QFont(fonts.front(),10));
    parity();selector();properties();gaps();persistence(temp);ui(app,argc>1?QString::fromLocal8Bit(argv[1]):temp.filePath("page.png"));lan(temp);
    std::cout<<"PASS "<<checks<<" prediction functional/config/UI assertions\n";
    return 0;
}
