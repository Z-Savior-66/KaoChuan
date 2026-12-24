#include "pages/StatsPage.h"
#include "runtime/pipeline_timings.h"
#include "runtime/kx_diagnostics.h"
#include "runtime/aim_telemetry.h"
#include <QTemporaryDir>
#include <QDir>
#include <QPushButton>
#include <QLabel>
#include <QApplication>
#include <QTableWidget>
#include <QTimer>
#include <QScrollArea>
#include <QScrollBar>
#include <QFontDatabase>
#include <QFont>
#include <cstdio>
#include <mutex>
#include "config/config.h"
#include "config/config_bridge.h"
#include "config/ConfigManager.h"
Config config;std::recursive_mutex configMutex;
ConfigBridge::ConfigBridge():QObject(nullptr){}
ConfigBridge& ConfigBridge::instance(){static ConfigBridge bridge;return bridge;}
void ConfigBridge::markDirty(){}
void ConfigBridge::onSaveTimeout(){}
void ConfigBridge::syncFromRuntime(){}
ConfigManager::ConfigManager():QObject(nullptr){}
ConfigManager& ConfigManager::instance(){static ConfigManager manager;return manager;}
void ConfigManager::notifyRuntimeReloaded(){emit configLoaded();}
int main(int argc,char** argv){
    QApplication app(argc,argv);
    QTemporaryDir fixtures;const auto oldCwd=QDir::currentPath();
    if(!fixtures.isValid()||!QDir::setCurrent(fixtures.path()))return 9;
    struct RestoreCwd {QString path;~RestoreCwd(){QDir::setCurrent(path);}} restore{oldCwd};
    QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/msyh.ttc"));
    QFontDatabase::addApplicationFont(QStringLiteral("C:/Windows/Fonts/segoeui.ttf"));
    app.setFont(QFont(QStringLiteral("Microsoft YaHei"),10));
    StatsPage page;page.resize(1020,900);page.show();
    runtime::timing::note(runtime::timing::Step::ColorCompute,1.25,123,1);
    runtime::timing::setMode(true,true,true);
    auto* start=page.findChild<QPushButton*>("kxDiagnosticsStart");
    auto* stop=page.findChild<QPushButton*>("kxDiagnosticsStop");
    auto* open=page.findChild<QPushButton*>("kxDiagnosticsOpen");
    if(!start||!stop||!open||!start->isEnabled()||stop->isEnabled()||open->isEnabled())return 3;
    start->click();if(start->isEnabled()||!stop->isEnabled())return 4;
    QTimer publisher;
    QObject::connect(&publisher,&QTimer::timeout,[&]{runtime::AimOverlayState state;state.valid=true;state.pid_algorithm=3;
        state.ballistic_flags=3;state.ballistic_prediction_ms=750;state.lead_requested=500;state.lead_applied=320;state.lead_limit=320;
        state.ballistic_flags|=16|64|128;state.ballistic_requested_y=-100;state.ballistic_applied_y=-80;state.ballistic_limit_y=80;
        state.ballistic_flags|=256;state.ballistic_prediction_ms_y=300;
        runtime::publishAimOverlay(state);});publisher.start(100);
    QTimer::singleShot(650,[&]{
        auto* table=page.findChild<QTableWidget*>("pipelineTimingTable");
        auto* ballistic=page.findChild<QLabel*>("ballisticPredictionStatus");
        if(!ballistic || !ballistic->text().contains(QStringLiteral("预测时间触顶")) ||
           !ballistic->text().contains(QStringLiteral("偏移触顶"))){app.exit(7);return;}
        if(!ballistic->text().contains(QStringLiteral("Y 需求 -100.0 / 当前 -80.0 / 上限 ±80.0"))||
           !ballistic->text().contains(QStringLiteral("P 响应稳定限制"))||!ballistic->text().contains(QStringLiteral("FF 已补足"))){app.exit(8);return;}
        if(!ballistic->text().contains(QStringLiteral("预测 300.0 ms"))||!ballistic->text().contains(QStringLiteral("Y 预测时间触顶"))){app.exit(10);return;}
        if(!table||table->rowCount()!=int(runtime::timing::count)||
            table->item(int(runtime::timing::Step::ColorCompute),1)->text()!=QStringLiteral("1.250")||
            table->item(int(runtime::timing::Step::InputUploadGpu),1)->text()!=QStringLiteral("未采样")){
            std::fputs("Timing table validation failed\n",stderr);app.exit(1);return;
        }
        auto* scroll=page.findChild<QScrollArea*>();
        scroll->ensureWidgetVisible(argc>2?ballistic:page.findChild<QWidget*>("kxDiagnosticsCard"),0,80);
        app.processEvents();
        if(argc>1&&!page.grab().save(QString::fromLocal8Bit(argv[1]))){app.exit(2);return;}
        stop->click();runtime::kx::shutdown();
        QTimer::singleShot(600,[&]{
            if(!start->isEnabled()||stop->isEnabled()||!open->isEnabled()) {app.exit(5);return;}
            auto* status=page.findChild<QLabel*>("kxDiagnosticsStatus");
            if(!status||!status->text().contains(QStringLiteral("已保存"))){app.exit(6);return;}
            std::puts("Offscreen timing table: rows, values, missing samples and rendering passed");
            std::puts("Live ballistic telemetry reached StatsPage: prediction and offset limits visible");
            std::puts("Offscreen timing table and Kx start/stop/export button/status lifecycle passed");app.exit(0);
        });
    });
    return app.exec();
}
