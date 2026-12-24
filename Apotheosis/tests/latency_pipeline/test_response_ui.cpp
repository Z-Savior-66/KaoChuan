#include "pages/JanusControlPage.h"
#include "widgets/GamepadMappingWidget.h"
#include "hardware/SecondaryBoxWidget.h"
#include "hardware/HardwareActions.h"
#include <QLabel>
#include <chrono>
#include <thread>
#include "config/config_bridge.h"
#include "config/config.h"
#include "runtime/config_snapshot.h"
#include "config/ConfigManager.h"
#include "mouse/janus_driver.h"
#include "../../../shared/qt/style/Theme.h"
#include <QApplication>
#include <QTemporaryDir>
#include <QFontDatabase>
#include <QSpinBox>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QTabWidget>
#include <QPushButton>
#include <QScrollArea>
#include <cassert>
#include <mutex>
std::mutex inputDeviceMutex;
std::shared_ptr<mouse_driver::JanusDriver> janusDriver;
std::string janusLastError;
Config config;
std::recursive_mutex configMutex;
std::shared_ptr<mouse_driver::IDriver> secondaryInputDriver;
std::string secondaryInputLastError;
void reconnectKeyboardDevice(){}
namespace mouse_driver {std::vector<std::string> backendNames(){return {"MAKCU","MAKCUNEW","KMBOXNET","FERRUM","DHZBOX_MINI","CAT","CPBOX","PNA","JANUS","WINDOWS"};}}
namespace runtime_config {void publish(){} std::shared_ptr<const Config> read(){std::lock_guard lock(configMutex);return std::make_shared<const Config>(config);}}
ConfigBridge::ConfigBridge():QObject(nullptr){}
ConfigBridge& ConfigBridge::instance(){static ConfigBridge value;return value;}
void ConfigBridge::markDirty(){runtime_config::publish();}
void ConfigBridge::onSaveTimeout(){}
int main(int argc,char** argv){
    QApplication app(argc,argv);QFontDatabase::addApplicationFont("C:/Windows/Fonts/msyh.ttc");ApotheosisTheme::apply(app);
    QTemporaryDir temp;assert(temp.isValid());auto path=temp.path()+"/config.ini";
    {GamepadMappingWidget mapping;
        for(unsigned i=0;i<GP_SWAP_DELAY_COUNT;i++){auto* delay=mapping.findChild<QSpinBox*>(QStringLiteral("gamepadSwitchDelay%1").arg(i+1));assert(delay&&delay->value()==0);delay->setValue(i*175);}
        auto* forceNormal=mapping.findChild<QComboBox*>("gamepadForceNormal");auto* forceSwapped=mapping.findChild<QComboBox*>("gamepadForceSwapped");assert(forceNormal&&forceSwapped);
        forceNormal->setCurrentIndex(forceNormal->findData(0x3a));forceSwapped->setCurrentIndex(forceSwapped->findData(0x3b));
        auto saved=mapping.configuration();saved[GP_X_SECOND]=4;saved[GP_X_THIRD]=5;Config stored;stored.janus_gamepad_config=janus::gamepadHex(saved);
        const auto file=(temp.path()+"/delays.ini").toStdString();assert(stored.saveConfig(file));Config loaded;assert(loaded.loadConfig(file));
        janus::GamepadConfig parsed;assert(janus::gamepadFromHex(loaded.janus_gamepad_config,parsed));assert(parsed==saved);
        GamepadMappingWidget reopened;reopened.setConfiguration(parsed);assert(parsed[GP_X_SECOND]==4&&parsed[GP_X_THIRD]==5);
        assert(reopened.findChild<QComboBox*>("gamepadForceNormal")->currentData().toInt()==0x3a&&reopened.findChild<QComboBox*>("gamepadForceSwapped")->currentData().toInt()==0x3b);
        for(unsigned i=0;i<GP_SWAP_DELAY_COUNT;i++)assert(reopened.findChild<QSpinBox*>(QStringLiteral("gamepadSwitchDelay%1").arg(i+1))->value()==i*175);
        if(argc>1){reopened.resize(1220,1000);reopened.show();for(auto* button:reopened.findChildren<QPushButton*>())if(button->text().contains(QStringLiteral("更多布局切换")))button->click();app.processEvents();
            auto* scroll=reopened.findChild<QScrollArea*>();assert(scroll);scroll->ensureWidgetVisible(reopened.findChild<QSpinBox*>("gamepadSwitchDelay4"));app.processEvents();
            assert(reopened.grab().save(QString::fromLocal8Bit(argv[1])+".per-key.png"));scroll->ensureWidgetVisible(reopened.findChild<QComboBox*>("gamepadForceSwapped"));app.processEvents();assert(reopened.grab().save(QString::fromLocal8Bit(argv[1])+".force.png"));}
    }
    auto& manager=ConfigManager::instance();assert(manager.load(path));
    manager.setInputMethod("OLIVERBOX");
    assert(manager.inputMethod()=="OLIVERBOX");
    Config oliver;oliver.input_method="OLIVERBOX";
    const auto oliverPath=temp.filePath("oliverbox.ini").toStdString();
    assert(oliver.saveConfig(oliverPath));
    Config loadedOliver;assert(loadedOliver.loadConfig(oliverPath));
    assert(loadedOliver.input_method=="OLIVERBOX");
    {
        JanusControlPage page;auto* normal=page.findChild<QSpinBox*>("gpNormalGain");auto* switched=page.findChild<QSpinBox*>("gpSwitchedGain");assert(normal&&switched);
        page.findChild<QSpinBox*>("gamepadSwitchDelay1")->setValue(90);page.findChild<QSpinBox*>("gamepadSwitchDelay2")->setValue(190);
        page.findChild<QComboBox*>("gamepadForceNormal")->setCurrentIndex(page.findChild<QComboBox*>("gamepadForceNormal")->findData(0x1e));page.findChild<QComboBox*>("gamepadForceSwapped")->setCurrentIndex(page.findChild<QComboBox*>("gamepadForceSwapped")->findData(0x1f));
        normal->setValue(720);assert(switched->value()==160);switched->setValue(300);assert(normal->value()==720);
        page.findChild<QSpinBox*>("gpNormalCompensation")->setValue(12);page.findChild<QSpinBox*>("gpSwitchedCompensation")->setValue(0);
        page.findChild<QSpinBox*>("gpSwitchedAds")->setValue(90);page.findChild<QSpinBox*>("gpSwitchedReturn")->setValue(120);
        page.findChild<QSpinBox*>("gpSwitchedSmoothing")->setValue(3);page.findChild<QCheckBox*>("gpSwitchedInvertX")->setChecked(true);
        page.findChild<QComboBox*>("gpSwitchedCurve")->setCurrentIndex(1);
        janus::GamepadConfig stored;assert(janus::gamepadFromHex(manager.janusGamepadConfig().toStdString(),stored));
        assert(gp_parameter(stored.data(),GP_GAIN_LO)==720 && stored[GP_DEADZONE]==12);
        uint8_t p[12];gp_response_get(stored.data(),1,p);assert(gp_response_parameter(p,GPR_GAIN)==300 && p[GPR_DEADZONE]==0 && p[GPR_FLAGS]==2);
        auto* role=page.findChild<QComboBox*>("janusDeviceRole");assert(role&&role->count()==2);role->setCurrentIndex(1);
        QLabel* resultLabel=nullptr;for(auto* label:page.findChildren<QLabel*>())if(label->text().startsWith(QString::fromUtf8(u8"本页显示待应用设置")))resultLabel=label;
        assert(resultLabel);const auto previousMessage=resultLabel->text();
        HardwareActions::instance().run(QString::fromUtf8(u8"Janus 另一角色操作"),[]{return HardwareActions::Result{true,QStringLiteral("other role completed")};});
        for(unsigned i=0;i<100&&HardwareActions::instance().busy();i++){app.processEvents();std::this_thread::sleep_for(std::chrono::milliseconds(2));}
        assert(!HardwareActions::instance().busy()&&resultLabel->text()==previousMessage);
        assert(page.findChild<QSpinBox*>("gamepadSwitchDelay1")->value()==0);page.findChild<QSpinBox*>("gamepadSwitchDelay1")->setValue(80);page.findChild<QSpinBox*>("gamepadSwitchDelay2")->setValue(180);
        assert(page.findChild<QComboBox*>("gamepadForceNormal")->currentData().toInt()==0);page.findChild<QComboBox*>("gamepadForceNormal")->setCurrentIndex(page.findChild<QComboBox*>("gamepadForceNormal")->findData(0x20));page.findChild<QComboBox*>("gamepadForceSwapped")->setCurrentIndex(page.findChild<QComboBox*>("gamepadForceSwapped")->findData(0x21));
        assert(normal->value()==160&&switched->value()==160);normal->setValue(432);switched->setValue(654);
        janus::GamepadConfig keyboard;assert(janus::gamepadFromHex(config.secondary_box.janus_gamepad_config,keyboard));
        assert(gp_parameter(keyboard.data(),GP_GAIN_LO)==432);gp_response_get(keyboard.data(),1,p);assert(gp_response_parameter(p,GPR_GAIN)==654);
        role->setCurrentIndex(0);assert(normal->value()==720&&switched->value()==300);assert(page.findChild<QSpinBox*>("gamepadSwitchDelay1")->value()==90&&page.findChild<QSpinBox*>("gamepadSwitchDelay2")->value()==190);
        role->setCurrentIndex(1);assert(normal->value()==432&&switched->value()==654);assert(page.findChild<QSpinBox*>("gamepadSwitchDelay1")->value()==80&&page.findChild<QSpinBox*>("gamepadSwitchDelay2")->value()==180);role->setCurrentIndex(0);
        assert(config.saveConfig((temp.path()+"/dual.ini").toStdString()));Config saved;assert(saved.loadConfig((temp.path()+"/dual.ini").toStdString()));
        assert(saved.secondary_box.janus_gamepad_config==config.secondary_box.janus_gamepad_config);
        SecondaryBoxWidget connection;connection.useNetworkTarget("192.168.7.3",17891);
        assert(config.secondary_box.enabled&&config.secondary_box.method=="JANUS"&&config.secondary_box.janus_ip=="192.168.7.3");
        role->setCurrentIndex(0);assert(page.findChild<QComboBox*>("gamepadForceNormal")->currentData().toInt()==0x1e);role->setCurrentIndex(1);assert(page.findChild<QComboBox*>("gamepadForceNormal")->currentData().toInt()==0x20);role->setCurrentIndex(0);
        assert(config.janus_ip=="192.168.7.2");
        manager.save();
        auto* dialog=page.findChild<QDialog*>();assert(dialog);dialog->show();auto* tabs=dialog->findChild<QTabWidget*>();assert(tabs);tabs->setCurrentIndex(1);
        page.findChild<QTabWidget*>("gamepadResponseTabs")->setCurrentIndex(1);app.processEvents();
        if(argc>1)assert(dialog->grab().save(QString::fromLocal8Bit(argv[1])));
    }
    assert(manager.load(path));JanusControlPage reopened;
    assert(reopened.findChild<QSpinBox*>("gamepadSwitchDelay1")->value()==90&&reopened.findChild<QSpinBox*>("gamepadSwitchDelay2")->value()==190);
    assert(reopened.findChild<QComboBox*>("gamepadForceNormal")->currentData().toInt()==0x1e&&reopened.findChild<QComboBox*>("gamepadForceSwapped")->currentData().toInt()==0x1f);
    assert(reopened.findChild<QSpinBox*>("gpNormalGain")->value()==720 && reopened.findChild<QSpinBox*>("gpSwitchedGain")->value()==300);
    assert(reopened.findChild<QSpinBox*>("gpNormalCompensation")->value()==12 && reopened.findChild<QSpinBox*>("gpSwitchedCompensation")->value()==0);
    assert(reopened.findChild<QCheckBox*>("gpSwitchedInvertX")->isChecked());
    puts("Independent response UI: primary/secondary board edits, endpoint separation, all switched controls, persistence and reload passed (offscreen)");
}
