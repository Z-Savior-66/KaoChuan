#include "config/config.h"
#include "widgets/AimControllerFile.h"
#include "widgets/PidAlgorithmSelector.h"
#include "control/recovered_aim_controller.h"
#include <QApplication>
#include <QFontDatabase>
#include <QLabel>
#include <QTemporaryDir>
#include <QVBoxLayout>
#include <QImage>
#include <iostream>
#include <mutex>
#include <limits>

Config config;
std::recursive_mutex configMutex;
int checks=0;
void check(bool ok,const char* why){++checks;if(!ok){std::cerr<<"FAIL: "<<why<<'\n';std::exit(1);}}
void leadRangeChecks(const QTemporaryDir& temp){
    using namespace control;
    for(int mode:{1,2}){
        for(float value:{0.f,1.f,2.5f,5.f,6.f,50.f,100.f,101.f,-1.f,std::numeric_limits<float>::infinity(),std::numeric_limits<float>::quiet_NaN()}){
            RecoveredPidConfig p;p.algorithm=mode;p.leadHalfBox=value;RecoveredPid pid;pid.setConfig(p);
            const float expected=std::isfinite(value)?std::clamp(value,0.f,100.f):0.f;
            check(pid.config().leadHalfBox==expected,"runtime accepts 0..5 and bounds invalid lead");
        }
        for(float value:{0.f,1.f,2.5f,5.f,50.f,100.f}){
            ControllerConfig cfg;cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;cfg.buckets.byClassId={Bucket::Aim};
            RecoveredPidConfig p;p.algorithm=mode;p.leadHalfBox=value;p.kpX=.001f;p.kiX=p.kdX=0;
            p.deadzoneX=0;p.smoothMaxPixel=1000;p.maskY=true;
            RecoveredAimController controller;controller.setConfig(cfg,p);double peak=0;
            for(int k=0;k<60;++k){
                ControlInput in;in.cross={320,320};in.dtSec=in.trackingDtSec=1./240;in.frameIndex=in.captureSequence=k+1;
                in.nowUs=in.observationTimeUs=1000000+int64_t(k*1000000./240);
                in.candidates={{{280+2.*k,260,80,120},0,.99}};
                const auto out=controller.update(in);
                check(out.hasTarget&&std::abs(out.leadLimit-40*value)<1e-4,"controller uses configured half-box multiple");
                check(std::isfinite(out.leadApplied)&&std::abs(out.leadApplied)<=40*value+1e-4,"controller stays within configured lead limit");
                peak=std::max(peak,std::abs(out.leadApplied));
            }
            if(value>=5)check(peak>40,"each algorithm can exceed the previous one-half-box cap");
        }
    }
    Config source;source.hotkeys.resize(1);auto& h=source.hotkeys[0];
    for(int bank=0;bank<3;++bank){
        auto& saved=h.pid_parameters[bank];saved.seed(hotkey_pid::active(h,bank));
        for(int mode=0;mode<3;++mode)saved.algorithms[mode].leadHalfBox=2.5f+bank*.5f+mode*.75f;
        hotkey_pid::active(h,bank)=saved.algorithms[bank];
    }
    const auto verify=[&](const HotkeyProfile& loaded){
        for(int bank=0;bank<3;++bank){
            const auto expected=hotkey_pid::snapshot(h,bank),actual=hotkey_pid::snapshot(loaded,bank);
            for(int mode=0;mode<3;++mode)check(actual.algorithms[mode].leadHalfBox==expected.algorithms[mode].leadHalfBox,"all nine lead settings above 1 survive save/reopen");
        }
    };
    const auto ini=temp.filePath("lead.ini");check(source.saveConfig(ini.toStdString()),"save lead INI");
    Config loaded;check(loaded.loadConfig(ini.toStdString()),"reopen lead INI");verify(loaded.hotkeys[0]);
    QString error;const auto json=temp.filePath("lead.json");check(aim_controller_file::save(json,h,error),"save lead JSON");
    HotkeyProfile imported;check(aim_controller_file::load(json,imported,error),"reopen lead JSON v3");verify(imported);
    QJsonObject document;{QFile file(json);check(file.open(QIODevice::ReadOnly),"read lead JSON");document=QJsonDocument::fromJson(file.readAll()).object();}
    for(int version:{1,2}){
        auto older=document;older.insert("version",version);
        {QFile file(json);check(file.open(QIODevice::WriteOnly),"write older JSON lead fixture");file.write(QJsonDocument(older).toJson());}
        check(aim_controller_file::load(json,imported,error),"older JSON versions accept expanded lead range");
        for(int bank=0;bank<3;++bank)check(hotkey_pid::active(imported,bank).leadHalfBox==hotkey_pid::active(h,bank).leadHalfBox,"older JSON active lead is retained");
    }
    auto invalid=document.value("scope").toObject();invalid.insert("lead_half_box",100.01);document.insert("scope",invalid);
    {QFile file(json);check(file.open(QIODevice::WriteOnly),"write out-of-range JSON");file.write(QJsonDocument(document).toJson());}
    imported=h;check(!aim_controller_file::load(json,imported,error),"JSON rejects values above 5");verify(imported);
    {QFile file(ini);check(file.open(QIODevice::WriteOnly),"write legacy lead fixture");file.write("[hotkey.0]\nname = legacy lead\nrecovered_pid_lead_half_box = 5\nrecovered_secondary_pid_lead_half_box = 101\nrecovered_scope_pid_lead_half_box = 2.5\n");}
    check(loaded.loadConfig(ini.toStdString()),"load legacy lead fixture");
    check(loaded.hotkeys[0].recovered_pid.leadHalfBox==5&&loaded.hotkeys[0].recovered_secondary_pid.leadHalfBox==100&&loaded.hotkeys[0].recovered_scope_pid.leadHalfBox==2.5f,"legacy active INI accepts 5 and clamps above 5");
    std::cout<<"PASS lead 0..100: two controller paths, nine INI/JSON banks, legacy formats and invalid values\n";
}
int main(int argc,char** argv){
    QApplication app(argc,argv);QTemporaryDir temp;check(temp.isValid(),"temporary profile");
    leadRangeChecks(temp);
    const auto fontId=QFontDatabase::addApplicationFont(QString::fromLocal8Bit(qgetenv("WINDIR"))+"/Fonts/msyh.ttc");
    const auto fonts=QFontDatabase::applicationFontFamilies(fontId);if(!fonts.isEmpty())app.setFont(QFont(fonts.front(),10));
    Config original;original.hotkeys.resize(1);auto& profile=original.hotkeys[0];profile.name="PID variants";
    QWidget panel;panel.setWindowTitle(QStringLiteral("三套瞄准控制方案"));auto* layout=new QVBoxLayout(&panel);
    layout->addWidget(new QLabel(QStringLiteral("瞄准控制器 · 控制方案")));
    auto* main=createPidAlgorithmSelector("recovered",&panel);layout->addWidget(main);
    auto* scope=createPidAlgorithmSelector("recoveredScope",&panel);layout->addWidget(scope);
    layout->addWidget(new QLabel(QStringLiteral("经典 PID：原测试版，保持运动提前\n观测 PID：保留原完整预测与补偿\n弹道观测 PID：按框高与速度提前，状态独立")));
    check(main->count()==2&&scope->count()==2,"only classic and observed are selectable");
    check(main->currentData().toInt()==2,"classic is UI default");
    QObject::connect(main,QOverload<int>::of(&QComboBox::currentIndexChanged),[&](int){profile.recovered_pid.algorithm=main->currentData().toInt();});
    QObject::connect(scope,QOverload<int>::of(&QComboBox::currentIndexChanged),[&](int){profile.recovered_scope_pid.algorithm=scope->currentData().toInt();});
    for(int mode:{1,2}){
        main->setCurrentIndex(main->findData(mode));scope->setCurrentIndex(scope->findData((mode==1?2:1)));
        profile.recovered_secondary_pid.algorithm=mode;
        const auto ini=temp.filePath("pid.ini");check(original.saveConfig(ini.toStdString()),"save INI modes");
        Config loaded;check(loaded.loadConfig(ini.toStdString()),"load INI modes");
        check(loaded.hotkeys[0].recovered_pid.algorithm==mode,"main INI mode persisted");
        check(loaded.hotkeys[0].recovered_scope_pid.algorithm==(mode==1?2:1),"scope INI mode independent");
        check(loaded.hotkeys[0].recovered_secondary_pid.algorithm==mode,"secondary INI mode independent");
        QString error;const auto json=temp.filePath("controller.json");
        check(aim_controller_file::save(json,profile,error),"export JSON modes");HotkeyProfile imported;
        check(aim_controller_file::load(json,imported,error),"import JSON modes");
        check(imported.recovered_pid.algorithm==mode&&imported.recovered_scope_pid.algorithm==(mode==1?2:1)&&
              imported.recovered_secondary_pid.algorithm==mode,"all three banks survive JSON");
    }
    QString error;auto bank=aim_controller_file::bank(profile.recovered_pid);bank.remove("algorithm");
    const auto compatibleJson=temp.filePath("compatible.json");
    QJsonObject document;
    {QFile file(temp.filePath("controller.json"));check(file.open(QIODevice::ReadOnly),"read exported controller");document=QJsonDocument::fromJson(file.readAll()).object();}
    document.insert("version",1);
    for(const auto* name:{"default","secondary","scope"}){auto oldBank=document.value(name).toObject();oldBank.remove("algorithm");document.insert(name,oldBank);}
    const auto writeDocument=[&](){QFile file(compatibleJson);check(file.open(QIODevice::WriteOnly),"write compatibility fixture");file.write(QJsonDocument(document).toJson());};
    writeDocument();HotkeyProfile oldImported;oldImported.recovered_pid.algorithm=2;
    check(aim_controller_file::load(compatibleJson,oldImported,error)&&oldImported.recovered_pid.algorithm==2&&
          oldImported.recovered_secondary_pid.algorithm==2&&oldImported.recovered_scope_pid.algorithm==2,"version 1 imports all banks as classic");
    document.insert("version",2);writeDocument();oldImported.recovered_pid.algorithm=2;oldImported.recovered_pid.kpX=.777f;
    check(!aim_controller_file::load(compatibleJson,oldImported,error)&&oldImported.recovered_pid.algorithm==2&&
          oldImported.recovered_pid.kpX==.777f,"version 2 missing algorithm rejects without changing live profile");
    control::RecoveredPidConfig unused;
    check(aim_controller_file::readBank(bank,unused,error)&&unused.algorithm==0,"old controller bank defaults classic");
    check(!aim_controller_file::readBank(bank,unused,error,true),"new format requires algorithm");
    for(const QJsonValue value:{QJsonValue(4),QJsonValue(-1),QJsonValue(.5),QJsonValue("1")}){
        bank.insert("algorithm",value);unused.algorithm=2;
        check(!aim_controller_file::readBank(bank,unused,error)&&unused.algorithm==2,"invalid JSON is rejected atomically");
    }
    const auto legacyIni=temp.filePath("legacy.ini");
    {QFile file(legacyIni);check(file.open(QIODevice::WriteOnly),"old INI open");file.write("[hotkey.0]\nname = old\nrecovered_pid_kp_x = 0.7\n");}
    Config legacy;check(legacy.loadConfig(legacyIni.toStdString()),"old INI load");
    check(legacy.hotkeys[0].recovered_pid.kpX==.7f,"old INI fixture loads the intended profile");
    for(const auto& h:legacy.hotkeys)check(h.recovered_pid.algorithm==2&&h.recovered_scope_pid.algorithm==2,"old INI keeps classic");
    main->setCurrentIndex(main->findData(2));scope->setCurrentIndex(scope->findData(1));panel.resize(660,260);panel.show();app.processEvents();
    if(argc>1){QImage image(panel.size(),QImage::Format_ARGB32);image.fill(Qt::white);panel.render(&image);check(image.save(QString::fromLocal8Bit(argv[1])),"save selector preview");}
    std::cout<<"PASS PID selector UI, bank INI/JSON roundtrip, old defaults and invalid import: "<<checks<<" checks\n";
}
