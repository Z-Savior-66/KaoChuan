#include "pages/BallisticFile.h"
#include "widgets/BallisticPlot.h"
#include <QTabBar>
#include "runtime/ballistic_runtime.h"
#include "pages/BallisticTraceDialog.h"
#include <QLineF>
#include "keyboard/hotkey_selection.h"
#include <set>
#include <QListWidget>
#include "pages/BloodyLibrary.h"
#include <QTableWidget>
#include <QFileDialog>
#include <QInputDialog>
#include <numeric>
#include <QMessageBox>
#include <QDialogButtonBox>
#include <QPlainTextEdit>
#include <QClipboard>
#include <QImage>
#include <QMouseEvent>
#include <QPainter>
#include <QDoubleSpinBox>

void chordRecoilRegression() {
    using namespace runtime;
    using namespace control;
    for (const int mode : {1,2,4}) {
        ControllerConfig cfg;
        cfg.frameWidth=cfg.frameHeight=cfg.fovWidth=cfg.fovHeight=640;
        cfg.buckets.byClassId={Bucket::Aim}; cfg.targetSwitchDelayMs=100;
        RecoveredPidConfig p; p.algorithm=mode; p.motionPixelsPerCountX=1;
        RecoveredAimController normal, delayed;
        delayed.setConfig(cfg,p); auto instant=cfg; instant.targetSwitchDelayMs=0; normal.setConfig(instant,p);
        for (int i=0; i<60; ++i) {
            ControlInput in; in.dtSec=in.trackingDtSec=.01; in.cross={320,320};
            in.nowUs=in.observationTimeUs=1000000+i*10000;
            in.frameIndex=in.captureSequence=i+1; in.detectionFrameFresh=true;
            in.candidates={{{470.-i,280.,35.,65.},0,.99}};
            const auto a=normal.update(in), b=delayed.update(in);
            check(a.engaged && b.engaged && a.counts.x==b.counts.x && a.counts.y==b.counts.y,
                  "normal tracking output identical with and without switch delay");
        }
        // Isolate association and output continuity from derivative braking during the imposed 40 px steps.
        p.kdX=0; p.kiX=0;
        RecoveredAimController ctl; ctl.setConfig(cfg,p);
        int frame=0;
        auto step=[&](double center, double feedback) {
            ControlInput in; in.dtSec=in.trackingDtSec=.01; in.cross={320,320};
            in.nowUs=in.observationTimeUs=1000000+frame*10000;
            in.frameIndex=in.captureSequence=++frame; in.detectionFrameFresh=true;
            in.motionEventSum={feedback,0}; in.candidates={{{center-8,298,16,44},0,.99}};
            return ctl.update(in);
        };
        int id=step(530,0).targetId;
        for (double x : {490.,450.,410.,370.}) {
            const auto out=step(x,40);
            check(out.engaged && out.targetId==id && out.counts.x>0, "continuous first pull during rapid camera travel");
        }
        for (int i=0;i<10;++i)
            check(step(110,0).idleReason==ControlOutput::IdleReason::SwitchDelay, "genuinely different target waits once");
        const auto acquired=step(110,0);
        check(acquired.engaged && acquired.targetId!=id,"second target acquired at deadline");
        for(double x : {150.,190.,230.,270.}) {
            const auto out=step(x,-40);
            check(out.engaged && out.targetId==acquired.targetId && out.counts.x<0,"continuous pull after the switch");
        }
        ctl.reset();
        const int original = step(100,0).targetId;
        check(step(535,0).idleReason==ControlOutput::IdleReason::SwitchDelay,"challenger enters confirmation");
        for (int i=1; i<10; ++i) {
            const auto out = step(535-40*std::min(i,4), i<=4 ? 40 : 0);
            check(out.idleReason==ControlOutput::IdleReason::SwitchDelay,
                  "camera travel does not bypass the configured switch wait");
        }
        const auto admitted = step(375,0);
        check(admitted.engaged && admitted.targetId!=original,
              "camera motion during confirmation does not restart the wait");
    }
}

void hotkeyBallisticPlaybackRegression() {
    using namespace runtime::ballistics;
    Config cfg;
    cfg.recoil_global_enabled=true;
    cfg.recoil_global_input="None";
    cfg.hotkeys.resize(3);
    cfg.active_hotkey_group=cfg.hotkeys[0].group;
    cfg.hotkeys[0].keys={"LeftMouseButton"};
    cfg.hotkeys[0].name="Left";
    cfg.hotkeys[0].ballistic_plan="c:1";
    cfg.hotkeys[0].ballistic_bindings["c:1"].trigger="RightMouseButton";
    cfg.hotkeys[1].keys={"RightMouseButton"};
    cfg.hotkeys[1].name="Right";
    cfg.hotkeys[1].ballistic_plan="c:2";
    cfg.hotkeys[1].ballistic_bindings["c:2"].trigger="LeftMouseButton";
    cfg.hotkeys[2].keys={"LeftMouseButton","RightMouseButton"};
    cfg.hotkeys[2].keys_chord=true;
    cfg.hotkeys[2].enabled=false;
    cfg.hotkeys[2].ballistic_plan="c:3";
    cfg.aimpoint_recoil_profiles.resize(3);
    cfg.aimpoint_recoil_profiles[0].name="First";
    cfg.aimpoint_recoil_profiles[0].steps={{0,1,2},{10,3,4}};
    cfg.aimpoint_recoil_profiles[1].name="Second";
    cfg.aimpoint_recoil_profiles[1].steps={{0,10,20},{20,30,40}};
    cfg.aimpoint_recoil_profiles[2].name="Chord";
    cfg.aimpoint_recoil_profiles[2].steps={{0,100,200}};
    LibraryPlayback player;
    std::set<std::string> keys;
    auto tick=[&](int time,int x,int y,bool ready=true){
        auto pressed=[&](const std::string& key){return keys.contains(key);};
        const int selected=selectActiveHotkeyIndex(cfg.hotkeys,cfg.active_hotkey_group,[&](const auto& desired){
            return std::any_of(desired.begin(),desired.end(),pressed);
        });
        const auto result=player.advance(cfg,selected,time,pressed,bloody_library::find,ready);
        check(result.x==x && result.y==y,("hotkey playback at "+std::to_string(time)).c_str());
    };
    keys={"LeftMouseButton"};
    tick(0,0,0);
    keys.insert("RightMouseButton");
    tick(5,1,2);
    tick(15,3,4);
    keys.erase("LeftMouseButton");
    tick(20,0,0);
    keys.insert("LeftMouseButton");
    auto before=cfg;
    std::swap(cfg.hotkeys[0],cfg.hotkeys[1]);
    player.updateConfiguration(before,cfg,bloody_library::find);
    tick(25,10,20);
    tick(45,30,40);
    cfg.hotkeys[2].enabled=true;
    tick(50,100,200);
    keys.erase("RightMouseButton");
    tick(55,0,0);
    keys.insert("RightMouseButton");
    tick(60,100,200);
    tick(65,0,0,false);
    tick(70,100,200);

    cfg.hotkeys[2].enabled=false;
    cfg.recoil_link_enabled=true;
    cfg.recoil_master_on="Add";
    cfg.recoil_master_off="Subtract";
    cfg.recoil_pause_keys={"Escape"};
    cfg.hotkeys[0].ballistic_bindings["c:1"]={false,"None",{true,{"Key1"},{"Key2","G"},{"F1"}}};
    cfg.hotkeys[0].ballistic_bindings["c:2"].link={true,{"Key2"},{"G"},{"F2"}};
    cfg.hotkeys[1].ballistic_bindings["c:1"]={true,"F6+RightMouseButton"};
    keys.clear();
    tick(100,0,0);
    keys={"Key1"};
    tick(105,0,0);
    keys={"RightMouseButton"};
    tick(110,1,2);
    tick(120,3,4);
    keys.insert("Escape");
    tick(130,0,0);
    keys.erase("Escape");
    tick(135,1,2);
    keys={"Key2","RightMouseButton","LeftMouseButton"};
    tick(140,10,20);
    keys.erase("Key2");
    tick(145,0,0);
    keys.insert("F2");
    tick(150,0,0);
    keys={"RightMouseButton","LeftMouseButton"};
    tick(155,0,0);
    keys.insert("F2");
    tick(160,10,20);
    keys.insert("Subtract");
    tick(165,0,0);
    keys={"Add","RightMouseButton","LeftMouseButton"};
    tick(170,10,20);
    keys.insert("G");
    tick(175,0,0);
    keys={"LeftMouseButton","F6"};
    tick(180,0,0);
    cfg.hotkeys[0].enabled=false;
    keys.insert("RightMouseButton");
    tick(185,1,2);
    keys.erase("LeftMouseButton");
    tick(190,0,0);
    const auto& hk=cfg.hotkeys[1];
    const auto always=player.advance(cfg,1,200,[](const auto& key){return key=="F6" || key=="RightMouseButton";},
                                      bloody_library::find,true);
    check(hk.keys==std::vector<std::string>{"LeftMouseButton"} && !always.x && !always.y,
          "an active index alone does not bypass the physical hotkey");
}

void ballisticLibraryRegression() {
    using namespace runtime::ballistics;
    hotkeyBallisticPlaybackRegression();
    QString error;
    const auto steps=ballistic_file::parseRows("wait_ms,dx,dy\n0,1,3\n20,-4,5\n40,3,-2",error);
    check(error.isEmpty() && steps.size()==3,"CSV preserves waits and signed device counts");
    const auto xml=QByteArray("<Root><DefaultMacro><KeyDown><Syntax>MoveR 1 3\nDelay 20 ms\nMoveR -4 5\nDelay 40 ms\nMoveR 3 -2</Syntax></KeyDown></DefaultMacro></Root>");
    check(ballistic_file::readFile(xml,error)==steps,"Oscar and CSV produce the same device actions");
    for (const auto& bad: {QByteArray("10,3,9999999999999"),QByteArray("0,0,0"),QByteArray("0,1,1\ninvalid"),QByteArray(64,'\0'),
          QByteArray("<Root><DefaultMacro><KeyDown><Syntax>MoveR 2 4\nGoto 1</Syntax></KeyDown></DefaultMacro></Root>")}) {
        error.clear();check(ballistic_file::readFile(bad,error).empty() && !error.isEmpty(),"invalid trajectory rejected atomically");
    }
    Playback player;
    auto at=[&](int64_t t,int x,int y){auto delta=player.advance(t,steps);check(delta.x==x&&delta.y==y,"timed device delta");};
    at(1000,1,3);at(1019,0,0);at(1020,-4,5);at(1059,0,0);at(1060,3,-2);at(1800,0,0);
    player.reset();at(2000,1,3);at(2060,-1,3);at(2061,0,0);
    auto allHeld=[](const std::vector<std::string>& keys) {
        return std::all_of(keys.begin(),keys.end(),[](const auto& key){return key=="LeftMouseButton" || key=="F6";});
    };
    check(!runtime::recoilInputHeld("None",false,allHeld) &&
          runtime::recoilInputHeld("LeftMouseButton+F6",false,allHeld) &&
          !runtime::recoilInputHeld("LeftMouseButton+RightMouseButton",false,allHeld) &&
          !runtime::recoilInputHeld("LeftMouseButton+LeftMouseButton",false,allHeld),
          "playback uses only its explicit physical input or chord");

    config=Config{};
    config.hotkeys.resize(2);
    config.hotkeys[0].name="Left";
    config.hotkeys[0].keys={"LeftMouseButton"};
    config.hotkeys[1].name="Right";
    config.hotkeys[1].keys={"RightMouseButton"};
    for (auto& hotkey : config.hotkeys) setAimSource(hotkey, HotkeyAimSource::Ballistic);
    AimpointRecoilPage page;
    page.resize(740,520);
    page.show();
    QApplication::processEvents();
    auto* plans=page.findChild<QTableWidget*>("ballisticPlans");
    const auto& builtins=bloody_library::builtins();
    check(plans && builtins.size()==124 && plans->rowCount()==124 && config.hotkeys.size()==2,
          "all verified built-in timelines load for both hotkeys");
    check(!page.findChild<QComboBox*>("ballisticPlan") && !page.findChild<QPushButton*>("sampleRecoilReticle") &&
          !page.findChild<QDoubleSpinBox*>("recoilSpeed") && !page.findChild<QComboBox*>("recoilClass"),
          "library exposes a checkable list of timed movement plans");
    const QString m4Path=QStringLiteral("切换/M-M4A1-红点切换开镜.mgn2");
    const std::string m4Id="b:"+m4Path.toStdString();
    int m4row=-1;
    for (int row=0;row<plans->rowCount();++row)
        if (plans->item(row,0)->data(Qt::UserRole).toString().toStdString()==m4Id) m4row=row;
    check(m4row>=0,"M4A1 is selectable directly from the embedded library");
    plans->setCurrentCell(m4row,1);
    check(config.hotkeys[0].ballistic_plan.empty(),"highlighting rows never activates playback");
    const int other=m4row==0?1:0;
    const auto secondId=plans->item(other,0)->data(Qt::UserRole).toString().toStdString();
    plans->item(m4row,0)->setCheckState(Qt::Checked);
    plans->item(other,0)->setCheckState(Qt::Checked);
    check(plans->item(m4row,0)->checkState()==Qt::Unchecked && config.hotkeys[0].ballistic_plan==secondId,
          "checking a second plan replaces the first on the same hotkey");
    auto* hotkeys=page.findChild<QComboBox*>("ballisticHotkey");
    check(hotkeys && hotkeys->count()==2,"existing aim hotkeys available on recoil page");
    hotkeys->setCurrentIndex(1);
    plans->item(m4row,0)->setCheckState(Qt::Checked);
    check(config.hotkeys[0].ballistic_plan==secondId && config.hotkeys[1].ballistic_plan==m4Id &&
          config.aimpoint_recoil_profiles.empty() && bloody_library::find(config,m4Id)->steps.size()==313,
          "the second hotkey keeps a different plan");
    setAimSource(config.hotkeys[0], HotkeyAimSource::Crosshair);
    page.refresh();
    check(hotkeys->count()==1 && hotkeys->currentData().toInt()==1 &&
          config.hotkeys[0].ballistic_plan==secondId,
          "switching to crosshair hides that hotkey without deleting its plan");
    setAimSource(config.hotkeys[0], HotkeyAimSource::Ballistic);
    page.refresh();
    check(hotkeys->count()==2 && hotkeys->findData(0)>=0 && config.hotkeys[0].ballistic_plan==secondId,
          "switching back restores the hidden hotkey and the previous plan");
    hotkeys->setCurrentIndex(0);
    auto* search=page.findChild<QLineEdit*>("ballisticSearch");
    search->setText("M-M4A1");
    check(!plans->isRowHidden(m4row) && config.hotkeys[0].ballistic_plan==secondId,"filter retains checked plans");
    search->clear();
    check(page.grab().save("ballistic-page.png"),"standalone ballistic library renders");
    QTemporaryDir dir;
    const auto path=dir.filePath("ballistic.ini").toStdString();
    Config loaded;
    check(config.saveConfig(path) && loaded.loadConfig(path) &&
          loaded.hotkeys[0].ballistic_plan==secondId && loaded.hotkeys[1].ballistic_plan==m4Id &&
          bloody_library::find(loaded,m4Id)->steps.size()==313,
          "selected built-in IDs roundtrip per hotkey");

    auto rowForPlan = [plans](const std::string& id) {
        for (int row = 0; row < plans->rowCount(); ++row)
            if (plans->item(row, 0)->data(Qt::UserRole).toString().toStdString() == id) return row;
        return -1;
    };
    auto doubleEdit = [&](const std::string& id, auto useEditor) {
        const int row = rowForPlan(id);
        check(row >= 0 && !plans->isRowHidden(row), "editable plan row is present");
        auto* item = plans->item(row, 1);
        plans->scrollToItem(item, QAbstractItemView::PositionAtCenter);
        QApplication::processEvents();
        const QPoint center = plans->visualItemRect(item).center();
        check(plans->viewport()->rect().contains(center), "plan name is in the viewport");
        QObject timerScope;
        bool opened = false;
        QTimer::singleShot(0, &timerScope, [&] {
            auto* dialog = QApplication::activeModalWidget();
            auto* table = dialog ? dialog->findChild<QTableWidget*>("ballisticStepTable") : nullptr;
            check(table != nullptr, "double-click opens the movement step editor");
            opened = true;
            useEditor(dialog, table);
        });
        auto send = [&](QEvent::Type type, Qt::MouseButtons buttons) {
            QMouseEvent event(type, center, plans->viewport()->mapToGlobal(center),
                              Qt::LeftButton, buttons, Qt::NoModifier);
            QApplication::sendEvent(plans->viewport(), &event);
        };
        send(QEvent::MouseButtonPress, Qt::LeftButton);
        send(QEvent::MouseButtonRelease, Qt::NoButton);
        send(QEvent::MouseButtonDblClick, Qt::LeftButton);
        send(QEvent::MouseButtonRelease, Qt::NoButton);
        check(opened, "double-click dispatches the editor");
    };
    const auto original = bloody_library::find(config, m4Id)->steps;
    config.hotkeys[0].ballistic_bindings[m4Id] = {false, "GamepadRT", {true, {"F9"}, {}, {}}};
    const auto builtInBinding = config.hotkeys[0].ballistic_bindings.at(m4Id);
    const auto beforeEdit = config;
    doubleEdit(m4Id, [&](QWidget* dialog, QTableWidget* table) {
        check(table->rowCount() == 313 && table->item(0,0)->text() == "1" && table->item(0,1)->text() == "-1",
              "embedded timeline opens with its original steps");
        dialog->findChild<QLineEdit*>("ballisticPlanName")->setText(QStringLiteral("内置弹道二次编辑"));
        table->item(0,0)->setText("0");
        table->item(0,1)->setText("17");
        check(dialog->grab().save("ballistic-edit-existing.png"), "existing plan editor renders");
        dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
    });
    auto edited = original;
    edited.front().waitMs = 0;
    edited.front().dx = 17;
    check(config.aimpoint_recoil_profiles.empty() && config.hotkeys[1].ballistic_plan == m4Id &&
          config.hotkeys[0].ballistic_bindings.at(m4Id) == builtInBinding && plans->rowCount() == 124 &&
          bloody_library::find(config, m4Id)->steps == edited &&
          bloody_library::find(beforeEdit, m4Id)->steps == original,
          "embedded edit replaces the effective steps under the same ID and preserves bindings");
    check(config.saveConfig(path) && loaded.loadConfig(path) &&
          loaded.hotkeys[1].ballistic_plan == m4Id && loaded.hotkeys[0].ballistic_bindings.at(m4Id) == builtInBinding &&
          bloody_library::find(loaded, m4Id)->steps == edited,
          "embedded edits and linkage reload from INI");
    config = loaded;
    page.refresh();
    doubleEdit(m4Id, [&](QWidget* dialog, QTableWidget* table) {
        check(table->item(0,1)->text() == "17", "editing again opens last saved values");
        table->item(0,1)->setText("99");
        dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Cancel)->click();
    });
    check(bloody_library::find(config, m4Id)->steps == edited, "cancelling another edit keeps saved values");
    auto runtimeBefore = beforeEdit;
    auto runtimeAfter = config;
    for (auto* fixture : {&runtimeBefore, &runtimeAfter}) {
        fixture->active_hotkey_group = fixture->hotkeys[1].group;
        fixture->recoil_global_enabled = true;
        fixture->recoil_global_input = "None";
    }
    const auto pressed = [](const auto& key) { return key == "RightMouseButton"; };
    LibraryPlayback changedPlayback;
    const auto startup = changedPlayback.advance(runtimeBefore, 1, 1000, pressed, bloody_library::find, true);
    check(startup.x == 0 && startup.y == 0, "original embedded sequence still waits its initial interval");
    changedPlayback.updateConfiguration(runtimeBefore, runtimeAfter, bloody_library::find);
    const auto updated = changedPlayback.advance(runtimeAfter, 1, 1001, pressed, bloody_library::find, true);
    check(updated.x == 17 && updated.y == edited.front().dy, "playback picks up the saved edit");

    QTimer::singleShot(0,[&]{
        auto* dialog=QApplication::activeModalWidget();
        check(dialog!=nullptr,"step editor opens");
        dialog->findChild<QLineEdit*>("ballisticPlanName")->setText(QStringLiteral("自建测试"));
        auto* table=dialog->findChild<QTableWidget*>("ballisticStepTable");
        table->setRowCount(int(steps.size()));
        for (int row=0;row<table->rowCount();++row) {
            const auto& step=steps[size_t(row)];
            table->setItem(row,0,new QTableWidgetItem(QString::number(step.waitMs)));
            table->setItem(row,1,new QTableWidgetItem(QString::number(step.dx)));
            table->setItem(row,2,new QTableWidgetItem(QString::number(step.dy)));
        }
        check(dialog->grab().save("ballistic-step-editor.png"),"timed movement editor renders");
        dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
    });
    page.findChild<QPushButton*>("newBallisticPlan")->click();
    check(config.aimpoint_recoil_profiles.size()==1 &&
          bloody_library::find(config,"c:1")->steps==steps,"authored timeline is an independent custom plan");
    page.findChild<QPushButton*>("copyBallisticSteps")->click();
    check(QApplication::clipboard()->text()==ballistic_file::toText(steps),"copy preserves timed rows");
    QTimer::singleShot(0,[&]{
        auto* dialog=qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
        check(dialog!=nullptr,"paste asks for a new plan name");
        dialog->setTextValue(QStringLiteral("复制测试"));
        dialog->accept();
    });
    page.findChild<QPushButton*>("pasteBallisticSteps")->click();
    check(config.aimpoint_recoil_profiles.size()==2 && bloody_library::find(config,"c:2")->steps==steps,
          "paste produces the same editable sequence");
    const std::vector<BallisticStep> visuallyEdited{{0,2,2},{30,-4,2},{60,2,-1}};
    doubleEdit("c:1", [&](QWidget* dialog, QTableWidget* table) {
        auto* graph = static_cast<BallisticPlot*>(dialog->findChild<QWidget*>("ballisticTrajectoryPlot"));
        auto* tabs = dialog->findChild<QTabBar*>("ballisticPlotMode");
        auto* undo = dialog->findChild<QPushButton*>("undoBallisticEdit");
        auto* redo = dialog->findChild<QPushButton*>("redoBallisticEdit");
        check(graph && tabs && undo && redo, "editor includes the plot, timing view and editing history");
        dialog->resize(820, 520);
        QApplication::processEvents();
        check(graph->width()>=300 && table->width()>=285, "plot and numeric table fit together");
        table->setCurrentCell(1,0);
        const auto first = graph->markerPosition(0);
        const auto original = graph->markerPosition(1);
        const double scale = (first.x()-original.x())/4.0;
        check(scale>1 && graph->rect().contains(original.toPoint()), "trajectory uses cumulative device counts");
        auto eventAt = [&](QEvent::Type type, QPointF position, Qt::MouseButton button, Qt::MouseButtons buttons) {
            QMouseEvent event(type, position, graph->mapToGlobal(position.toPoint()), button, buttons, Qt::NoModifier);
            QApplication::sendEvent(graph, &event);
        };
        const auto moved = original+QPointF(2*scale,-scale);
        eventAt(QEvent::MouseButtonPress,original,Qt::LeftButton,Qt::LeftButton);
        eventAt(QEvent::MouseMove,original+QPointF(scale,0),Qt::NoButton,Qt::LeftButton);
        eventAt(QEvent::MouseMove,moved,Qt::NoButton,Qt::LeftButton);
        eventAt(QEvent::MouseButtonRelease,moved,Qt::LeftButton,Qt::NoButton);
        auto rowIs = [table](int row, const BallisticStep& expected) {
            return table->item(row,0)->text().toInt()==expected.waitMs &&
                   table->item(row,1)->text().toInt()==expected.dx &&
                   table->item(row,2)->text().toInt()==expected.dy;
        };
        check(rowIs(0,steps[0]) && rowIs(1,{20,-2,4}) && rowIs(2,{40,1,-1}),
              "dragging a node updates its two adjacent segments and preserves other positions and timing");
        check(undo->isEnabled() && !redo->isEnabled(),"drag records an undo operation");
        undo->click();
        check(rowIs(0,steps[0]) && rowIs(1,steps[1]) && rowIs(2,steps[2]) &&
              !undo->isEnabled() && redo->isEnabled(), "one undo reverts all moves in the drag");
        redo->click();
        check(rowIs(1,{20,-2,4}) && rowIs(2,{40,1,-1}),"redo restores the exact trajectory edit");

        QTimer::singleShot(0,[&]{
            auto* scaleDialog=QApplication::activeModalWidget();
            check(scaleDialog && scaleDialog!=dialog, "whole-curve adjustments open");
            scaleDialog->findChild<QDoubleSpinBox*>("ballisticScaleX")->setValue(200);
            scaleDialog->findChild<QDoubleSpinBox*>("ballisticScaleY")->setValue(50);
            scaleDialog->findChild<QDoubleSpinBox*>("ballisticScaleTime")->setValue(150);
            scaleDialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
        });
        dialog->findChild<QPushButton*>("scaleBallisticSteps")->click();
        for (int row=0;row<3;++row)
            check(rowIs(row,visuallyEdited[row]),"whole-curve scaling preserves cumulative rounding and segment timing");
        undo->click();
        check(rowIs(1,{20,-2,4}) && rowIs(2,{40,1,-1}),"whole-curve adjustment is reversible");
        redo->click();
        check(dialog->grab().save("ballistic-visual-trajectory.png"), "trajectory editor renders at compact size");
        tabs->setCurrentIndex(1);
        eventAt(QEvent::MouseButtonPress,{graph->width()-20.,graph->height()/2.},Qt::LeftButton,Qt::LeftButton);
        eventAt(QEvent::MouseButtonRelease,{graph->width()-20.,graph->height()/2.},Qt::LeftButton,Qt::NoButton);
        check(table->currentRow()==2,"time-view click selects the corresponding segment");
        check(dialog->grab().save("ballistic-visual-time.png"), "timing view renders X/Y and current segment");
        tabs->setCurrentIndex(0);
        const auto lineStart = graph->markerPosition(0);
        const auto lineEnd = graph->markerPosition(1);
        const auto middle = lineStart+(lineEnd-lineStart)*.28;
        const double pixelsPerCount = (lineStart.x()-lineEnd.x())/4.0;
        check(QLineF(middle,lineStart).length()>9 && QLineF(middle,lineEnd).length()>9 &&
              QLineF(middle,graph->markerPosition(2)).length()>9,
              "test grabs the actual rendered line away from both nodes");
        eventAt(QEvent::MouseButtonPress,middle,Qt::LeftButton,Qt::LeftButton);
        eventAt(QEvent::MouseMove,middle+QPointF(pixelsPerCount,0),Qt::NoButton,Qt::LeftButton);
        eventAt(QEvent::MouseButtonRelease,middle+QPointF(pixelsPerCount,0),Qt::LeftButton,Qt::NoButton);
        check(rowIs(0,{0,3,2}) && rowIs(1,{30,-4,2}) && rowIs(2,{60,1,-1}),
              "direct line dragging moves the local curve and preserves time and the distant endpoint");
        undo->click();
        check(rowIs(0,visuallyEdited[0]) && rowIs(2,visuallyEdited[2]),
              "one undo restores the dragged curve");
        dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
    });
    check(bloody_library::find(config,"c:1")->steps==visuallyEdited && config.saveConfig(path) &&
          loaded.loadConfig(path) && bloody_library::find(loaded,"c:1")->steps==visuallyEdited,
          "visually edited steps save and reload under the same plan");
    plans->setCurrentCell(rowForPlan("c:2"),1);
    auto chooseKeys=[](QPushButton* picker, const QStringList& keys){
        QTimer::singleShot(0,[&]{
            auto* chooser=QApplication::activeModalWidget();
            auto* list=chooser ? chooser->findChild<QListWidget*>("ballisticKeyChoices") : nullptr;
            check(list!=nullptr,"multi-key picker opens");
            for (int row=0;row<list->count();++row)
                list->item(row)->setCheckState(keys.contains(list->item(row)->data(Qt::UserRole).toString())
                    ? Qt::Checked : Qt::Unchecked);
            chooser->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
        });
        picker->click();
    };
    QTimer::singleShot(0,[&]{
        auto* dialog=QApplication::activeModalWidget();
        check(dialog!=nullptr,"default triggers and global linkage editor opens");
        chooseKeys(dialog->findChild<QPushButton*>("ballisticDefaultKeys"),{"LeftMouseButton","F6","RightMouseButton"});
        dialog->findChild<QCheckBox*>("ballisticLinkEnabled")->setChecked(true);
        check(dialog->grab().save("ballistic-global-link.png"),"global settings render");
        dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
    });
    page.findChild<QPushButton*>("ballisticGlobalSettings")->click();
    QTimer::singleShot(0,[&]{
        auto* dialog=QApplication::activeModalWidget();
        check(dialog!=nullptr,"per-plan trigger and linkage editor opens");
        dialog->findChild<QComboBox*>("ballisticTriggerSource")->setCurrentIndex(2);
        chooseKeys(dialog->findChild<QPushButton*>("ballisticOverrideKeys"),{"GamepadRT","F8"});
        dialog->findChild<QComboBox*>("ballisticTriggerMode")->setCurrentIndex(0);
        dialog->findChild<QCheckBox*>("ballisticPlanLink")->setChecked(true);
        check(dialog->grab().save("ballistic-plan-link.png"),"plan linkage editor renders");
        dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
    });
    page.findChild<QPushButton*>("ballisticBindingSettings")->click();
    page.findChild<QCheckBox*>("ballisticEnabled")->setChecked(true);
    check(config.saveConfig(path) && loaded.loadConfig(path) &&
          loaded.recoil_global_enabled && loaded.recoil_global_all_keys && loaded.recoil_link_enabled &&
          loaded.recoil_global_input=="LeftMouseButton+RightMouseButton+F6" &&
          loaded.hotkeys.size()==2 && loaded.hotkeys[0].ballistic_bindings.contains("c:2") &&
          loaded.hotkeys[0].ballistic_bindings.at("c:2").link.enabled &&
          loaded.hotkeys[0].ballistic_bindings.at("c:2").trigger=="F8+GamepadRT" &&
          loaded.hotkeys[0].ballistic_bindings==config.hotkeys[0].ballistic_bindings &&
          loaded.hotkeys[1].ballistic_bindings.empty() && loaded.hotkeys[0].ballistic_plan==secondId &&
          bloody_library::find(loaded,"c:2")->steps==steps,
          "multiple defaults, trigger override, linkage settings and custom steps roundtrip");

    QFile incoming(dir.filePath("incoming-fixture.csv"));
    check(incoming.open(QIODevice::WriteOnly), "future import fixture opens");
    incoming.write("wait_ms,dx,dy\n0,2,3\n12,-1,4\n");
    incoming.close();
    QTimer::singleShot(0, [&] {
        auto* dialog = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
        check(dialog != nullptr, "import opens the file chooser");
        dialog->selectFile(incoming.fileName());
        check(QMetaObject::invokeMethod(dialog, "accept", Qt::DirectConnection), "import accepts the chosen CSV");
    });
    page.findChild<QPushButton*>("importBallisticPlans")->click();
    const auto* imported = bloody_library::find(config, "c:3");
    check(imported && imported->steps == std::vector<BallisticStep>{{0,2,3},{12,-1,4}},
          "newly imported CSV becomes one editable row");
    search->setText("incoming-fixture");
    doubleEdit("c:3", [&](QWidget* dialog, QTableWidget* table) {
        check(table->rowCount() == 2 && table->item(1,2)->text() == "4",
              "imported timeline opens with parsed steps");
        dialog->findChild<QLineEdit*>("ballisticPlanName")->setText(QStringLiteral("导入后改名"));
        table->item(1,2)->setText("7");
        dialog->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
    });
    check(search->text().isEmpty() && config.aimpoint_recoil_profiles.size() == 3 &&
          bloody_library::find(config, "c:3")->name == QStringLiteral("导入后改名").toStdString(),
          "editing an imported row renames it in place and keeps it visible");
    check(config.saveConfig(path) && loaded.loadConfig(path) &&
          bloody_library::find(loaded, "c:3")->steps == std::vector<BallisticStep>{{0,2,3},{12,-1,7}},
          "later imports retain second edits on reload");

    const std::vector<QPointF> quantization{{10,10},{12,16},{16,22},{20,25}};
    QString traceError;
    check(ballistic_marks::makeSteps(quantization,62.5,2,3,traceError)==
              std::vector<BallisticStep>{{63,-1,-2},{62,-2,-2},{63,-2,-1}} &&
          ballistic_marks::makeSteps(quantization,62.5,0,3,traceError).empty() &&
          ballistic_marks::makeSteps(quantization,62.5,.001,3,traceError).empty(),
          "image tracing reverses cumulative displacement and conserves fractional shot timing");
    const auto firstImage = dir.filePath("first-segment.png");
    const auto nextImage = dir.filePath("next-segment.png");
    auto makeImage = [&](const QString& filename, const QColor& background, std::initializer_list<QPointF> shots) {
        QImage image(400,240,QImage::Format_RGB32);
        image.fill(background);
        {
            QPainter painter(&image);
            painter.setPen(Qt::NoPen);
            painter.setBrush(QColor("#e3d8be"));
            for (const auto& shot : shots) painter.drawEllipse(shot,4,4);
        }
        check(image.save(filename),"synthetic segment image fixture saves");
    };
    const QColor firstBackground("#353840");
    makeImage(firstImage,firstBackground,{{80,60},{140,110},{220,150}});
    makeImage(nextImage,QColor("#60585a"),{{100,90},{180,130},{210,150}});
    QImage contrastFixture(100,100,QImage::Format_RGB32);
    contrastFixture.fill(QColor("#a2a0a0"));
    {
        QPainter painter(&contrastFixture);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor("#242323"));
        painter.drawEllipse(QPointF(24,26),4,4);
        painter.drawRect(65,0,35,100);
    }
    const auto dark = ballistic_marks::snapImpact(contrastFixture,{27,29});
    const auto light = ballistic_marks::snapImpact(QImage(nextImage),{213,152});
    check(dark && QLineF(*dark,QPointF(24,26)).length()<.6 &&
          light && QLineF(*light,QPointF(210,150)).length()<.6 &&
          !ballistic_marks::snapImpact(contrastFixture,{63,50}) &&
          !ballistic_marks::snapImpact(contrastFixture,{36,70}),
          "optional impact refinement centers bright and dark marks while leaving edges and flat background alone");
    auto pixelAt = [](QWidget* canvas, QRectF bounds, QPointF coordinate) {
        const auto area = QRectF(canvas->rect()).adjusted(20,20,-20,-20);
        const auto scale = std::clamp(std::min(area.width()/std::max(12.,bounds.width()),
                                              area.height()/std::max(12.,bounds.height())),.00001,28.);
        return area.center()+(coordinate-bounds.center())*scale;
    };
    auto canvasGesture = [&](QWidget* canvas, QRectF bounds, QPointF start, QPointF finish) {
        auto send = [&](QEvent::Type type, const QPointF& point, Qt::MouseButton button, Qt::MouseButtons buttons) {
            const auto at = pixelAt(canvas,bounds,point);
            QMouseEvent event(type,at,canvas->mapToGlobal(at),button,buttons,Qt::NoModifier);
            QApplication::sendEvent(canvas,&event);
        };
        send(QEvent::MouseButtonPress,start,Qt::LeftButton,Qt::LeftButton);
        if (start!=finish) send(QEvent::MouseMove,finish,Qt::NoButton,Qt::LeftButton);
        send(QEvent::MouseButtonRelease,finish,Qt::LeftButton,Qt::NoButton);
    };
    auto canvasClick = [&](QWidget* canvas, QRectF bounds, QPointF point) {
        canvasGesture(canvas,bounds,point,point);
    };
    const std::vector<BallisticStep> traced{{60,-60,-50},{60,-80,-40},{60,-30,-20}};
    QTimer::singleShot(0,[&] {
        auto* dialog = QApplication::activeModalWidget();
        check(dialog && dialog->objectName()=="ballisticImageTrace","find ballistic opens the image tracing dialog");
        auto* canvas = dialog->findChild<QWidget*>("ballisticTraceCanvas");
        auto* segments = dialog->findChild<QListWidget*>("ballisticTraceSegments");
        auto* marks = dialog->findChild<QListWidget*>("ballisticTraceMarks");
        auto button = [&](const char* name){return dialog->findChild<QPushButton*>(name);};
        auto nearMark = [&](int row, QPointF expected) {
            const auto fields = marks->item(row)->text().split(' ',Qt::SkipEmptyParts);
            return QLineF(QPointF(fields[2].toDouble(),fields[4].toDouble()),expected).length()<.65;
        };
        auto addImages = [&](const QString& path) {
            QTimer::singleShot(0,[&] {
                auto* files = qobject_cast<QFileDialog*>(QApplication::activeModalWidget());
                check(files && files->fileMode()==QFileDialog::ExistingFiles,"image import permits selecting multiple files");
                files->selectFile(path);
                check(QMetaObject::invokeMethod(files,"accept",Qt::DirectConnection),"add traced image from file");
            });
            button("ballisticTraceAddImages")->click();
        };
        addImages(firstImage);
        const QRectF imageBounds(0,0,400,240);
        for (const auto& point : {QPointF(80,60),QPointF(140,110),QPointF(220,150)})
            canvasClick(canvas,imageBounds,point);
        check(segments->count()==1 && marks->count()==3,"first image accepts ordered manual marks");
        addImages(nextImage);
        auto* move = button("ballisticTraceMoveImage");
        check(move && move->isChecked(),"adding a later photo starts in the single-canvas move mode");
        canvasClick(canvas,imageBounds,{210,150});
        check(segments->count()==2 && marks->count()==3 && segments->item(0)->text().contains("first-segment.png"),
              "the preceding image and all manual marks are retained without marking when moving");
        canvasGesture(canvas,imageBounds,{100,90},{140,110});
        button("ballisticTraceFit")->click();
        const QRectF overlayBounds(0,0,440,260);
        const auto overlay = canvas->grab();
        check(overlay.toImage().pixelColor((pixelAt(canvas,overlayBounds,{20,10})*overlay.devicePixelRatio()).toPoint())==firstBackground,
              "both segment images appear on the same drawing surface after the drag");
        check(dialog->grab().save("ballistic-image-overlay.png"),"single-canvas alignment renders");
        move->click();
        auto* snap = dialog->findChild<QCheckBox*>("ballisticTraceSnap");
        check(!snap->isChecked(),"manual tracing is the default");
        canvasClick(canvas,overlayBounds,{253,172});
        check(marks->count()==4 && marks->item(3)->text().contains("X 173.0   Y 112.0"),
              "disabled refinement preserves the manual click");
        snap->setChecked(true);
        button("ballisticTraceCorrect")->click();
        check(marks->count()==4 && nearMark(3,{170,110}),
              "enabled refinement centers the selected photo's mark using its original pixels");
        snap->setChecked(false);
        check(marks->item(3)->text().contains("X 173.0   Y 112.0"),"the checkbox can restore raw manual coordinates");
        snap->setChecked(true);
        button("ballisticTraceUndo")->click();
        check(marks->count()==3,"undo restores the prior sequence across aligned segments");
        canvasClick(canvas,overlayBounds,{253,172});
        move->click();
        canvasGesture(canvas,overlayBounds,{250,170},{262,177});
        move->click();
        check(marks->item(2)->text().contains("X 140.0   Y 90.0") && nearMark(3,{182,117}),
              "readjusting a photo carries only the marks made on that image");
        move->click();
        canvasGesture(canvas,overlayBounds,{262,177},{250,170});
        move->click();
        check(dialog->grab().save("ballistic-image-trace.png"),"aligned marks and current background render");
        QTimer::singleShot(0,[&] {
            auto* convert = QApplication::activeModalWidget();
            check(convert && convert->objectName()=="ballisticImageConvert","image trace asks for timing and count conversion");
            convert->findChild<QDoubleSpinBox*>("ballisticImageInterval")->setValue(60);
            convert->findChild<QDoubleSpinBox*>("ballisticImageGainX")->setValue(1);
            convert->findChild<QDoubleSpinBox*>("ballisticImageGainY")->setValue(1);
            convert->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Ok)->click();
        });
        button("ballisticTraceGenerate")->click();
        QTimer::singleShot(0,[&] {
            auto* editor = QApplication::activeModalWidget();
            auto* table = editor ? editor->findChild<QTableWidget*>("ballisticStepTable") : nullptr;
            check(config.aimpoint_recoil_profiles.size()==3 && table && table->rowCount()==3,
                  "generated image trace opens as an editable draft");
            for (int i=0;i<table->rowCount();++i) {
                check(table->item(i,0)->text().toInt()==traced[i].waitMs &&
                      table->item(i,1)->text().toInt()==traced[i].dx &&
                      table->item(i,2)->text().toInt()==traced[i].dy,
                      "step matches the clicked global coordinates across images");
            }
            editor->findChild<QDialogButtonBox*>()->button(QDialogButtonBox::Save)->click();
        });
    });
    page.findChild<QPushButton*>("fitBallisticPlan")->click();
    check(config.aimpoint_recoil_profiles.size()==4 && config.saveConfig(path) && loaded.loadConfig(path) &&
          loaded.aimpoint_recoil_profiles.back().steps==traced,"image trace saves as a regular editable plan");

    QFile oldSelection(dir.filePath("old-selection.ini"));
    check(oldSelection.open(QIODevice::WriteOnly),"single-plan fixture opens");
    oldSelection.write("recoil_settings_version=2\nrecoil_global_enabled=true\nrecoil_global_input=LeftMouseButton+F6\nrecoil_builtin_path=");
    oldSelection.write(m4Path.toUtf8());
    oldSelection.write("\n");
    oldSelection.close();
    check(loaded.loadConfig(oldSelection.fileName().toStdString()) && loaded.hotkeys[0].ballistic_plan==m4Id &&
          loaded.recoil_global_all_keys,"existing enabled single plan migrates with original all-keys trigger");

    QFile legacy(dir.filePath("legacy.ini"));
    check(legacy.open(QIODevice::WriteOnly),"legacy fixture opens");
    legacy.write("recoil_settings_version=1\n[hotkey.0]\nname=old\naimpoint_recoil_enabled=true\nrecoil_scopes=0 2\n"
                 "[recoil.hotkey.0.0.2]\nballistic_steps=20 -4 5 40 3 -2\n");
    legacy.close();
    check(loaded.loadConfig(legacy.fileName().toStdString()) && loaded.aimpoint_recoil_profiles.size()==1 &&
          loaded.aimpoint_recoil_profiles.front().steps==std::vector<BallisticStep>{{20,-4,5},{40,3,-2}} &&
          !loaded.recoil_global_enabled && loaded.hotkeys[0].ballistic_plan.empty(),
          "old timed overrides migrate once without arming playback");
    QFile resource(":/ballistics/sources.dat");check(resource.open(QIODevice::ReadOnly),"bundled source library available");
    const auto records=QJsonDocument::fromJson(qUncompress(resource.readAll())).array();
    int mgn=0,amc=0;for (const auto& entry:records) {
        const auto o=entry.toObject();const auto name=o["path"].toString();
        mgn+=name.endsWith(".mgn2");amc+=name.endsWith(".amc2");
        error.clear();const auto bytes=QByteArray::fromBase64(o["bytes"].toString().toLatin1());
        check(!bytes.isEmpty() && ballistic_file::readFile(bytes,error).empty(),"source retained without fabricating movement");
    }
    check(mgn==137 && amc==14,"complete source library");
    QByteArray m4bytes;
    std::vector<AimpointRecoilProfile> m4;
    QStringList skipped;
    int ready=0;
    for (const auto& entry:bloody_library::records()) {
        const auto row=entry.toObject();
        const auto bytes=QByteArray::fromBase64(row["bytes"].toString().toLatin1());
        check(QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex())==row["sha256"].toString(),"source fingerprint");
        if (row["timeline"].toString().isEmpty()) {
            check(!row["status"].toString().isEmpty(),"unavailable entry has a reason");
            continue;
        }
        ++ready;
        std::vector<AimpointRecoilProfile> batch;
        QStringList reasons;
        check(bloody_library::importOriginal(bytes,QFileInfo(row["path"].toString()),batch,reasons)
              && batch.size()==1 && reasons.isEmpty(),"direct source file import");
        const auto& seq=batch.front().steps;
        check(int(seq.size())==row["stepCount"].toInt(),"imported step count");
        const int duration=std::accumulate(seq.begin(),seq.end(),0,[](int t,const auto& s){return t+s.waitMs;});
        check(duration==row["durationMs"].toInt(),"imported duration");
        Playback replay;
        size_t next=0;
        int deadline=seq.front().waitMs;
        for (int tick=0; tick<=duration+7; tick+=7) {
            int dx=0,dy=0;
            while (next<seq.size() && deadline<=tick) {
                dx+=seq[next].dx;
                dy+=seq[next].dy;
                if (++next<seq.size()) deadline+=seq[next].waitMs;
            }
            const auto actual=replay.advance(1000+tick,seq);
            check(actual.x==dx && actual.y==dy,"imported timeline playback matches the scheduled increments");
        }
        check(next==seq.size(),"playback consumes the final source step");
        if (row["sha256"].toString()=="9235bbb1f09ccc03be141d6ef27e4b7f74239edafade0a47df27510feaf3fa08") {
            m4bytes=bytes;m4=std::move(batch);
        }
    }
    check(ready>0 && m4.size()==1,"M4A1 original opens");
    check(!bloody_library::importOriginal(m4bytes+"x",QFileInfo("M4A1.mgn2"),m4,skipped),"unknown content is never matched by name");
    check(m4.front().steps.size()==313 && m4.front().steps.front()==BallisticStep{1,-1,1}
          && m4.front().steps[1]==BallisticStep{5,-1,2},"M4A1 first firing movements");
    Playback originalPlayer;
    const auto start=originalPlayer.advance(100,m4.front().steps);
    const auto firstMove=originalPlayer.advance(101,m4.front().steps);
    const auto rest=originalPlayer.advance(1765,m4.front().steps);
    check(!start.x&&!start.y && firstMove.x==-1 && firstMove.y==1
          && firstMove.x+rest.x==8 && firstMove.y+rest.y==708,"complete M4A1 firing timeline");

    const auto packagePath=qEnvironmentVariable("APOTH_BLOODY_SOURCE_ZIP");
    if (!packagePath.isEmpty()) {
        QFile originalZip(packagePath);
        check(originalZip.open(QIODevice::ReadOnly),"user-supplied original package opens");
        std::vector<AimpointRecoilProfile> profiles;
        QStringList omitted;
        check(bloody_library::importOriginal(originalZip.readAll(),QFileInfo(packagePath),profiles,omitted)
              && int(profiles.size())==ready && omitted.isEmpty(),
              "actual original ZIP imports every verified profile");
    }
}
