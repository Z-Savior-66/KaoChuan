#include "pages/CrosshairPage.h"
#include "widgets/TriggerWorkflowEditor.h"
#include "config/ConfigManager.h"
#include "config/config.h"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFile>
#include <QFontDatabase>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QListWidget>
#include <QDir>
#include <QPushButton>
#include <QStackedWidget>
#include <QFileInfo>
#include "crosshair/reticle_templates.h"
#include <cstdlib>
#include <iostream>
void require(bool ok,const char* why){if(!ok){std::cerr<<"FAIL: "<<why<<'\n';std::exit(1);}}
int main(int argc,char** argv){
    QApplication app(argc,argv);
    const auto id=QFontDatabase::addApplicationFont(QString::fromLocal8Bit(qgetenv("WINDIR"))+"/Fonts/msyh.ttc");
    const auto families=QFontDatabase::applicationFontFamilies(id);
    if(!families.empty())app.setFont(QFont(families.front(),10));
    QTemporaryDir temp;require(temp.isValid(),"temporary configuration");
    const auto original=crosshair::reticleCatalog();const auto folder=temp.filePath(QStringLiteral("中文模板库"));QDir().mkpath(folder);
    for(const auto& path:QDir(QString::fromStdString(original->directory)).entryList(QDir::Files))QFile::copy(QString::fromStdString(original->directory)+"/"+path,folder+"/"+path);
    qputenv("APOTHEOSIS_RETICLE_DIR",folder.toUtf8());require(crosshair::reticleCatalog(true)->entries.size()>=15,"UTF-8 catalogue and PNGs load from a Chinese directory");
    auto& cm=ConfigManager::instance();const auto configPath=temp.filePath("settings.ini");
    QFile fixtureConfig(configPath);
    require(fixtureConfig.open(QIODevice::WriteOnly),"isolated config exists before loading the two test hotkeys");
    fixtureConfig.close();
    cm.load(configPath);
    ConfigManager::HotkeyData right, left;
    right.name="Right";
    right.keys={"RightMouseButton"};
    right.crosshairDetectEnabled=true;
    left.name="Left";
    left.keys={"LeftMouseButton"};
    cm.addHotkey(right);
    cm.addHotkey(left);
    CrosshairPage page;
    auto* hotkeys=page.findChild<QComboBox*>("crosshairBoundHotkey");
    require(hotkeys&&hotkeys->count()==1&&hotkeys->currentText().contains("Right"),
            "crosshair page only lists the matching hotkey");
    auto* algorithm=page.findChild<QComboBox*>("crosshairAlgorithm");
    auto* pixels=page.findChild<QSpinBox*>("crosshairMinPixels");
    auto* radius=page.findChild<QSpinBox*>("crosshairCloseRadius");
    auto* fullRange=page.findChild<QCheckBox*>("crosshairFullRange");
    require(fullRange&&fullRange->text()==QStringLiteral("找色全范围")&&!fullRange->isChecked(),"full-range switch exists and old profiles default off");
    fullRange->setChecked(true);require(cm.crosshairFullRange(),"full-range setting updates immediately");
    require(algorithm&&algorithm->count()==5&&pixels&&radius,"five algorithms and original control availability");
    for(int i=0;i<5;++i){
        algorithm->setCurrentIndex(i);
        require(pixels->isEnabled()==(i!=3)&&radius->isEnabled()==(i==2||i==4),"original algorithm-specific controls");
    }
    for(const char* name:{"crosshairOptimizationEnabled","crosshairRequireSameFrame","crosshairCacheFrames"})
        require(!page.findChild<QObject*>(name),"withdrawn controls are absent");
    auto* force=page.findChild<QCheckBox*>("crosshairForceNewResult");
    auto* frequency=page.findChild<QCheckBox*>("crosshairFrequencyEnabled");
    auto* multiplier=page.findChild<QDoubleSpinBox*>("crosshairFrequencyMultiplier");
    require(force&&frequency&&multiplier,"restored force and frequency controls");
    require(force->isChecked()&&!frequency->isChecked()&&!multiplier->isEnabled(),"restored defaults");
    force->setChecked(false);frequency->setChecked(true);multiplier->setValue(2.25);
    require(!cm.crosshairForceNewResult()&&cm.crosshairFrequencyEnabled()&&cm.crosshairFrequencyMultiplier()==2.25,"controls update persisted settings");
    multiplier->setValue(0);require(multiplier->value()==.1,"frequency lower bound");
    multiplier->setValue(100);require(multiplier->value()==16,"frequency upper bound");
    multiplier->setValue(2.25);
    cm.setCrosshairRectW(128);cm.setCrosshairRectH(96);cm.setCrosshairAlgorithm(4);cm.setCrosshairActivationDelayMs(30);
    require(cm.save(),"save existing crosshair settings");
    cm.load(configPath);cm.notifyRuntimeReloaded();
    require(cm.crosshairFullRange()&&fullRange->isChecked(),"full-range switch survives save/reload");
    require(cm.crosshairAlgorithm()==4&&cm.crosshairRectW()==128&&cm.crosshairRectH()==96&&cm.crosshairActivationDelayMs()==30,
        "retained settings survive rollback UI roundtrip");
    require(!force->isChecked()&&frequency->isChecked()&&multiplier->isEnabled()&&multiplier->value()==2.25,"restored controls reload saved values");
    cm.setCrosshairForceNewResult(true);cm.setCrosshairFrequencyEnabled(false);cm.notifyRuntimeReloaded();
    require(force->isChecked()&&!frequency->isChecked()&&!multiplier->isEnabled(),"profile reload updates widgets");
    right.crosshairDetectEnabled=false;
    left.crosshairDetectEnabled=true;
    cm.setHotkey(0,right);
    cm.setHotkey(1,left);
    cm.notifyRuntimeReloaded();
    require(hotkeys->count()==1&&hotkeys->currentData().toInt()==1,"crosshair selection follows a changed mode");
    cm.setCrosshairRectW(68);
    right.crosshairDetectEnabled=true;
    cm.setHotkey(0,right);
    cm.notifyRuntimeReloaded();
    hotkeys->setCurrentIndex(hotkeys->findData(0));
    if(cm.crosshairRectW()!=128||cm.readCrosshairProfile(1).crosshair_rect_w!=68)
        std::cerr<<"restored: selected "<<cm.crosshairEditHotkey()<<" widths "<<cm.crosshairRectW()
                 <<' '<<cm.readCrosshairProfile(1).crosshair_rect_w<<'\n';
    require(cm.crosshairRectW()==128&&cm.readCrosshairProfile(1).crosshair_rect_w==68,
            "hidden and restored hotkeys retain independent color parameters");
    Config runtime;runtime.crosshair_algorithm=4;runtime.crosshair_full_range=true;runtime.crosshair_force_new_result=false;runtime.crosshair_frequency_enabled=true;runtime.crosshair_frequency_multiplier=2.25;
    runtime.hotkeys.resize(2);runtime.hotkeys[0].crosshair_profile_configured=true;runtime.hotkeys[0].crosshair.crosshair_algorithm=2;
    runtime.capture_source="win32";runtime.aimpoint_recoil_reset_on_target=true;
    runtime.hotkeys[0].aim_path_mode=5;runtime.hotkeys[0].aim_path_random_amplitude=.23;
    runtime.world.distanceAimEnabled=true;runtime.world.distanceAimThresholdM=20;
    runtime.world.nearAimY={.8,.7,.6};runtime.world.farAimY={.4,.3,.2};
    runtime.hotkeys[0].crosshair.crosshair_rect_w=76;runtime.hotkeys[0].crosshair.crosshair_template_enabled=true;runtime.hotkeys[0].crosshair.crosshair_template_ids="delta-13110000093";
    runtime.hotkeys[0].crosshair.crosshair_colors={CrosshairColorProfileConfig{}};
    runtime.hotkeys[0].trigger_auto_stop=3;
    runtime.hotkeys[0].trigger_stop_restore_ms=75;
    runtime.hotkeys[0].trigger_auto_scope=2;
    runtime.hotkeys[0].trigger_scope_delay_ms=100;
    runtime.hotkeys[0].secondary_trigger_custom=true;
    runtime.hotkeys[0].secondary_trigger.trigger_auto_stop=3;
    runtime.hotkeys[0].secondary_trigger.trigger_stop_restore_ms=125;
    const auto ini=temp.filePath("runtime.ini").toStdString();require(runtime.saveConfig(ini),"runtime INI save");
    Config loaded;require(loaded.loadConfig(ini)&&loaded.crosshair_algorithm==4&&!loaded.crosshair_force_new_result&&loaded.crosshair_frequency_enabled&&loaded.crosshair_frequency_multiplier==2.25,"runtime INI roundtrip");
    require(loaded.crosshair_full_range&&!loaded.hotkeys[0].crosshair.crosshair_full_range&&crosshairProfileFor(loaded,1).crosshair_full_range,"global/full-range hotkey override and inheritance persist separately");
    require(loaded.hotkeys.size()==2&&loaded.hotkeys[0].crosshair_profile_configured&&loaded.hotkeys[0].crosshair.crosshair_algorithm==2&&loaded.hotkeys[0].crosshair.crosshair_rect_w==76&&loaded.hotkeys[0].crosshair.crosshair_template_ids=="delta-13110000093"&&loaded.hotkeys[0].crosshair.crosshair_colors.size()==1,"bound hotkey profile INI roundtrip");
    require(loaded.hotkeys[0].trigger_auto_stop==3&&loaded.hotkeys[0].trigger_stop_restore_ms==75&&
            loaded.hotkeys[0].trigger_scope_delay_ms==100&&loaded.hotkeys[0].secondary_trigger.trigger_auto_stop==3&&
            loaded.hotkeys[0].secondary_trigger.trigger_stop_restore_ms==125,"primary and secondary seamless stop persist independently");
    TriggerWorkflowEditor workflow;
    require(loaded.capture_source=="win32"&&loaded.aimpoint_recoil_reset_on_target&&loaded.hotkeys[0].aim_path_mode==5&&
            std::abs(loaded.hotkeys[0].aim_path_random_amplitude-.23)<1e-6,"Win32, recoil reset and random curve settings persist");
    require(loaded.world.distanceAimEnabled&&loaded.world.distanceAimThresholdM==20&&loaded.world.nearAimY==runtime.world.nearAimY&&loaded.world.farAimY==runtime.world.farAimY,
            "distance threshold and both Y segments persist independently in all three banks");
    workflow.load(loaded.hotkeys[0]);
    auto* stopMode=workflow.findChild<QComboBox*>("triggerStopMode");
    auto* restore=workflow.findChild<QSpinBox*>("triggerStopRestore");
    auto* scopeDelay=workflow.findChild<QSpinBox*>("triggerScopeDelay");
    auto* scopeMode=workflow.findChild<QComboBox*>("triggerScopeMode");
    require(stopMode&&restore&&scopeDelay&&scopeMode&&stopMode->currentData().toInt()==3&&restore->isEnabled()&&restore->value()==75,
            "seamless stop selector and duration load into workflow");
    require(scopeDelay->isEnabled()&&scopeDelay->value()==100,"automatic scope exposes independent settle delay");
    restore->setValue(90);scopeDelay->setValue(150);
    HotkeyProfile changedTrigger;workflow.save(changedTrigger);
    require(changedTrigger.trigger_auto_stop==3&&changedTrigger.trigger_stop_restore_ms==90&&changedTrigger.trigger_scope_delay_ms==150,
            "workflow saves all new trigger fields");
    scopeMode->setCurrentIndex(0);require(!scopeDelay->isEnabled(),"no scope disables only scope delay");
    stopMode->setCurrentIndex(1);require(!restore->isEnabled(),"legacy stop retains independent controls");
    require(!loaded.hotkeys[1].crosshair_profile_configured&&crosshairProfileFor(loaded,1).crosshair_algorithm==4,"legacy hotkeys inherit retained global settings");
    auto* binding=page.findChild<QComboBox*>("crosshairBoundHotkey");
    require(binding&&binding->count()==cm.hotkeyCount()&&binding->count()>=2,"per-hotkey color binding UI");
    require(!page.findChild<QComboBox*>("crosshairBoundMode"),"color page does not duplicate the hotkey aim source");
    binding->setCurrentIndex(0);cm.setCrosshairRectW(111);cm.setCrosshairAlgorithm(2);cm.setCrosshairTemplateIds("delta-13110000093");fullRange->setChecked(true);
    require(cm.crosshairRectW()==111&&cm.crosshairAlgorithm()==2&&cm.crosshairTemplateIds()=="delta-13110000093","binding retains all color parameters and templates");
    binding->setCurrentIndex(1);cm.setCrosshairRectW(77);cm.setCrosshairAlgorithm(4);fullRange->setChecked(false);binding->setCurrentIndex(0);
    require(cm.crosshairFullRange()&&fullRange->isChecked(),"full-range choice belongs to hotkey A");
    require(cm.crosshairRectW()==111&&cm.crosshairAlgorithm()==2,"hotkey A is isolated from B");
    binding->setCurrentIndex(1);require(cm.crosshairRectW()==77&&cm.crosshairAlgorithm()==4,"hotkey B has its own color settings");
    require(!cm.crosshairFullRange()&&!fullRange->isChecked(),"full-range B remains independently off");
    auto* templates=page.findChild<QListWidget*>("crosshairTemplateList");require(templates&&templates->count()>=15,"external thumbnails listed");
    templates->item(0)->setCheckState(Qt::Checked);require(!cm.crosshairTemplateIds().isEmpty(),"template activation persists per hotkey");
    auto* adapter=page.findChild<QCheckBox*>("crosshairTemplateEnabled");adapter->setChecked(true);algorithm->setCurrentIndex(1);require(adapter->isChecked()&&cm.crosshairAlgorithm()==1,"template adapter remains enabled for other algorithms");
    auto* anchorX=page.findChild<QDoubleSpinBox*>("crosshairTemplateAnchorX");const auto expectedAnchor=anchorX->value()+.25;anchorX->setValue(expectedAnchor);
    page.findChild<QPushButton*>("crosshairTemplateSaveAnchor")->click();require(QFile::exists(folder+"/calibration.json")&&std::abs(crosshair::reticleCatalog(true)->entries.front().anchor.x-expectedAnchor)<.01,"anchor calibration persists separately from shipped defaults");
    {
        ConfigManager::ColorProfile originalColor;originalColor.name="keep-existing";originalColor.hLow=77;originalColor.hHigh=81;
        cm.setCrosshairColors({originalColor});
        QString suggested;for(const auto& t:crosshair::reticleCatalog()->entries)if(!t.colors.empty()){suggested=QString::fromStdString(t.id);break;}
        require(!suggested.isEmpty(),"a shipped template has suggested colors");
        for(int row=0;row<templates->count();++row)if(templates->item(row)->data(Qt::UserRole).toString()==suggested)templates->setCurrentRow(row);
        auto* apply=page.findChild<QPushButton*>("crosshairTemplateApplyColors");require(apply,"append palette action exists");apply->click();
        const auto colors=cm.crosshairColors();require(colors.size()>1&&colors.front().name=="keep-existing"&&colors.front().hLow==77,"suggested colors append without changing the existing palette");
        apply->click();require(cm.crosshairColors().size()==colors.size(),"repeated palette application does not duplicate HSV ranges");
        const QString customId="custom-delete-test",customImage=customId+".png";
        QImage imported(16,16,QImage::Format_ARGB32);imported.fill(Qt::transparent);
        for(int i=3;i<13;++i){imported.setPixelColor(8,i,Qt::green);imported.setPixelColor(i,8,Qt::green);}
        require(imported.save(folder+"/"+customImage),"custom imported PNG fixture");
        QFile manifest(folder+"/custom.json");require(manifest.open(QIODevice::WriteOnly),"custom manifest fixture");
        manifest.write(QJsonDocument(QJsonObject{{"version",1},{"templates",QJsonArray{QJsonObject{{"id",customId},{"name","Delete me"},{"image",customImage},{"anchor",QJsonArray{8,8}},{"color","custom"}}}}}).toJson());manifest.close();
        cm.setCrosshairEditHotkey(0);cm.setCrosshairTemplateIds(customId);cm.setCrosshairTemplateEnabled(true);
        cm.setCrosshairEditHotkey(1);cm.setCrosshairTemplateIds(suggested+","+customId);page.findChild<QPushButton*>("crosshairTemplateReload")->click();
        require(crosshair::compileReticles(customId.toStdString(),1)->entries.size()==1,"imported image is compiled before deletion");
        for(int row=0;row<templates->count();++row)if(templates->item(row)->data(Qt::UserRole).toString()==customId)templates->setCurrentRow(row);
        auto* remove=page.findChild<QPushButton*>("crosshairTemplateDelete");require(remove&&remove->isEnabled(),"selected imported image can be deleted");remove->click();
        require(!QFile::exists(folder+"/"+customImage)&&!cm.crosshairTemplateIds().contains(customId)&&cm.crosshairTemplateIds().contains(suggested),"deletion removes owned image and active ID while retaining other selections");
        require(crosshair::compileReticles(customId.toStdString(),1)->entries.empty(),"deletion invalidates compiled template cache");
        require(cm.readCrosshairProfile(0).crosshair_template_ids.empty()&&!cm.readCrosshairProfile(0).crosshair_template_enabled,"deleting a shared image removes stale IDs from other hotkeys and disables an empty adapter");
        require(!remove->isEnabled(),"shipped templates cannot be deleted by the imported-image action");
    }
    cm.setCrosshairForceNewResult(false);cm.setCrosshairFrequencyEnabled(true);cm.notifyRuntimeReloaded();
    CrosshairPage laser(nullptr,true);
    require(!laser.findChild<QObject*>("crosshairFullRange"),"crosshair range switch does not alter laser mode");
    require(!laser.findChild<QObject*>("crosshairForceNewResult")&&!laser.findChild<QObject*>("crosshairFrequencyEnabled"),"scheduling options excluded from laser");
    require(laser.findChild<QSpinBox*>("crosshairMinPixels")->isEnabled()&&laser.findChild<QSpinBox*>("crosshairCloseRadius")->isEnabled(),"laser controls preserved");
    if(argc>1){QFile theme(QString::fromLocal8Bit(argv[1])+"/shared/qt/style/theme.qss");if(theme.open(QIODevice::ReadOnly))app.setStyleSheet(QString::fromUtf8(theme.readAll()));}
    page.resize(820,1250);page.show();app.processEvents();
    if(argc>2){QImage image(page.size(),QImage::Format_ARGB32_Premultiplied);image.fill(Qt::transparent);page.render(&image);require(image.save(QString::fromLocal8Bit(argv[2])),"UI render");}
    if(argc>2){
        workflow.load(changedTrigger);workflow.resize(1360,900);workflow.show();app.processEvents();
        auto* inspector=workflow.findChild<QStackedWidget*>();require(inspector,"workflow inspector exists");
        for(int step:{1,2}){
            inspector->setCurrentIndex(step);app.processEvents();
            QImage image(workflow.size(),QImage::Format_ARGB32_Premultiplied);image.fill(Qt::transparent);workflow.render(&image);
            const auto path=QFileInfo(QString::fromLocal8Bit(argv[2])).absolutePath()+QString("/trigger-step-%1.png").arg(step);
            require(image.save(path),"workflow UI render");
        }
    }
    std::cout<<"PASS fifth algorithm UI, original control availability, settings persistence and preserved laser page.\n";
}

