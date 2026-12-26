#include "config/config.h"
#include "config/ConfigManager.h"
#include "config/config_bridge.h"
#include "pages/AutoCapturePage.h"
#include "pages/AutoFlashPage.h"
#include "widgets/TriggerWorkflowEditor.h"
#include "widgets/ToggleSwitch.h"
#include <QApplication>
#include <QComboBox>
#include <QDate>
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QImage>
#include <QLabel>
#include <QSpinBox>
#include <QScrollArea>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <iostream>
#include <mutex>

Config config;std::recursive_mutex configMutex;
ConfigBridge::ConfigBridge():QObject(nullptr){}
ConfigBridge& ConfigBridge::instance(){static ConfigBridge value;return value;}
void ConfigBridge::markDirty(){}void ConfigBridge::flush(){}void ConfigBridge::onSaveTimeout(){}
void ConfigBridge::syncToRuntime(){}void ConfigBridge::syncFromRuntime(){}
namespace AutoCapture {void reset_session_counter(){}}
void require(bool ok,const char* text){if(!ok){std::cerr<<"FAIL: "<<text<<'\n';std::exit(1);}}
template<class T>T* find(QWidget& page,const char* name){auto* result=page.findChild<T*>(name);require(result!=nullptr,name);return result;}
void snapshot(QWidget& page,const QString& path,QApplication& app,QWidget* focus=nullptr){page.setObjectName("centralWidget");page.setAttribute(Qt::WA_StyledBackground,true);page.resize(1050,950);page.show();app.processEvents();if(focus)if(auto* scroll=page.findChild<QScrollArea*>())scroll->ensureWidgetVisible(focus,0,30);app.processEvents();QImage image(page.size(),QImage::Format_ARGB32_Premultiplied);image.fill(Qt::transparent);page.render(&image);require(image.save(path),"save UI preview");page.hide();}

int main(int argc,char** argv){
    QApplication app(argc,argv);QTemporaryDir temp;require(temp.isValid(),"temporary UI config");
    const auto fontId=QFontDatabase::addApplicationFont(QString::fromLocal8Bit(qgetenv("WINDIR"))+"/Fonts/msyh.ttc");
    const auto fonts=QFontDatabase::applicationFontFamilies(fontId);if(!fonts.isEmpty())app.setFont(QFont(fonts.front(),10));
    ConfigManager::instance().load(temp.filePath("settings.ini"));
    if(argc>1){QFile theme(QString::fromLocal8Bit(argv[1])+"/style/theme.qss");if(theme.open(QIODevice::ReadOnly))app.setStyleSheet(QString::fromUtf8(theme.readAll()));}
    const QString output=argc>2?QString::fromLocal8Bit(argv[2]):temp.path();QDir().mkpath(output);
    TriggerWorkflowEditor trigger;HotkeyProfile profile;profile.trigger_fire_mode=0;profile.trigger_reaction_delay_ms=80;
    trigger.load(profile);auto* reaction=find<QSpinBox>(trigger,"triggerReactionDelayMs");
    require(reaction->isEnabled()&&reaction->value()==80,"smart click exposes independent reaction");
    reaction->setValue(125);trigger.save(profile);require(profile.trigger_reaction_delay_ms==125,"primary reaction edit writes profile");
    profile.secondary_trigger.trigger_reaction_delay_ms=240;trigger.load(profile.secondary_trigger);reaction->setValue(260);trigger.save(profile.secondary_trigger);
    require(profile.trigger_reaction_delay_ms==125&&profile.secondary_trigger.trigger_reaction_delay_ms==260,"secondary reaction edits preserve primary");
    trigger.load(profile);trigger.findChild<QStackedWidget*>()->setCurrentIndex(3);snapshot(trigger,output+"/reaction-delay.png",app);
    AutoCapturePage capture;auto* date=find<ToggleSwitch>(capture,"autoCaptureDateSubdir");
    require(date->isChecked(),"daily folders default on");date->setChecked(false);require(!config.auto_capture_date_subdir,"daily folder toggle writes config");
    date->setChecked(true);require(config.auto_capture_date_subdir&&find<QLabel>(capture,"autoCaptureEffectiveDir")->text().contains(QDate::currentDate().toString("yyyy-MM-dd")),"effective directory previews today's date");
    snapshot(capture,output+"/daily-capture.png",app,find<QLabel>(capture,"autoCaptureEffectiveDir"));
    AutoFlashPage flash;auto* press=find<QSpinBox>(flash,"autoFlashPressMs");auto* cooldown=find<QSpinBox>(flash,"autoFlashCooldownMs");
    require(press->value()==40&&cooldown->value()==250,"flash timing defaults remain unchanged");
    press->setValue(180);cooldown->setValue(1200);require(config.auto_flash_press_ms==180&&config.auto_flash_cooldown_ms==1200,"flash timing edits reach runtime");
    auto* key=flash.findChild<QComboBox*>();for(auto* combo:flash.findChildren<QComboBox*>())if(combo->findData("WheelUp")>=0)key=combo;
    const int wheel=key->findData("WheelUp");require(wheel>=0,"wheel output exists");key->setCurrentIndex(wheel);require(!press->isEnabled()&&cooldown->isEnabled(),"wheel ignores hold time but retains cooldown");
    key->setCurrentIndex(key->findData("LeftMouseButton"));require(press->isEnabled(),"button output restores hold duration");
    snapshot(flash,output+"/flash-timing.png",app);
    config.auto_flash_press_ms=90;config.auto_flash_cooldown_ms=700;config.auto_capture_date_subdir=false;ConfigManager::instance().notifyRuntimeReloaded();
    require(press->value()==90&&cooldown->value()==700&&!date->isChecked(),"profile reload restores all new controls");
    std::cout<<"PASS independent trigger controls, daily folder preview and flash timing UI\n";
}
