#include "widgets/TopNavBar.h"
#include "widgets/SideNav.h"
#include "widgets/StatusBar.h"
#include "widgets/IconFont.h"
#include "pages/AimpointRecoilPage.h"
#include "pages/TargetPage.h"
#include <QStackedWidget>
#include <QScrollBar>
#include <QScrollArea>
#include <QJsonArray>
#include <QRawFont>
#include <QSvgGenerator>
#include <QSvgRenderer>
#include <QPainter>

void sharedNearDynamics(){
    for(int scope=0;scope<6;++scope)for(float strength:{.7f,3.f}){
        control::RecoveredPidConfig p;control::upgradePrediction(p.prediction);
        p.prediction.x.fill(strength);p.prediction.y.fill(strength);
        p.prediction.nearSize.fill(25);p.prediction.farSize.fill(5);
        p.prediction.scopeSmoothing.fill(35);p.prediction.scopeResponse.fill(75);
        auto q=p;p.prediction.nearSmoothing.fill(0);p.prediction.nearResponse.fill(0);
        q.prediction.nearSmoothing.fill(100);q.prediction.nearResponse.fill(100);
        control::ObservedPrediction a,b;control::Vec2 position{300,300};
        for(int i=0;i<180;++i){
            const double v=i<30?0:i<90?180:-160;position+=control::Vec2{v*.005,v*.003};
            const double height=i<60?80:i<120?48:16;
            auto x=a.update({position.x-12,position.y-height/2,24,height},position,{},{v,v*.6},{1,1},.005,p,scope,true,false,true,320,1000000+i*5000,0);
            auto y=b.update({position.x-12,position.y-height/2,24,height},position,{},{v,v*.6},{1,1},.005,q,scope,true,false,true,320,1000000+i*5000,0);
            near(x.applied.x,y.applied.x,"archived near smoothing/response cannot alter X");
            near(x.applied.y,y.applied.y,"archived near smoothing/response cannot alter Y");
        }
    }
}

void uiRefine(QApplication& app){
    const QString override=qEnvironmentVariable("APOTH_UI_EVIDENCE");
    const QString root=override.isEmpty()?QStringLiteral("D:/Kaochuan/Apotheosis/build/local-release/pipeline-checks/nov19-optic-model/ui/"):override;
    const auto cwd=QDir::currentPath();QDir::setCurrent(QStringLiteral("D:/Kaochuan/Apotheosis/Apotheosis/qt_ui"));IconFont::load();QDir::setCurrent(cwd);
    check(IconFont::available(),"actual application icon font loaded");
    const auto iconFont=QRawFont::fromFont(IconFont::font(16));std::cerr<<"icon font "<<iconFont.familyName().toStdString()<<" glyph="<<iconFont.glyphIndexesForString(QString(IconFont::glyph("target"))).front()<<'\n';
    config=Config{};config.hotkeys.resize(2);config.active_hotkey_group="Apex";
    for(int i=0;i<2;++i){auto& h=config.hotkeys[i];h.group="Apex";h.name=i?"Sniper":"Rifle";h.keys={i?"X2MouseButton":"RightMouseButton"};h.aim_classes.resize(1);h.aim_classes[0].class_id=0;
        for(int bank=0;bank<3;++bank){auto& p=hotkey_pid::active(h,bank);p.algorithm=4;control::upgradePrediction(p.prediction);p.prediction.scopeSmoothing.fill(50);p.prediction.scopeResponse.fill(50);}}
    // Production widgets in a layout-equivalent test shell. Auth/runtime publication
    // boundaries remain fixtures; this is not an authenticated MainWindow session.
    QWidget shell;shell.setObjectName("centralWidget");auto* outer=new QVBoxLayout(&shell);outer->setContentsMargins(0,0,0,0);outer->setSpacing(0);
    auto* top=new TopNavBar;top->setPrimaryItems({QStringLiteral("概览"),QStringLiteral("会话"),QStringLiteral("配置"),QStringLiteral("控制"),QStringLiteral("监控"),QStringLiteral("Janus 控制")});
    top->setCurrentPrimary(3);top->setProfiles({QStringLiteral("Apex 默认方案")},QStringLiteral("Apex 默认方案"));top->setAutoSaveEnabled(true);outer->addWidget(top);
    auto* body=new QHBoxLayout;body->setContentsMargins(0,0,0,0);body->setSpacing(0);outer->addLayout(body,1);
    auto* side=new SideNav;side->setItems(QStringLiteral("控制"),{QStringLiteral("瞄准设置"),QStringLiteral("弹道压枪"),QStringLiteral("自动爆闪"),QStringLiteral("准星找色"),QStringLiteral("镭射找色"),QStringLiteral("头身融合"),QStringLiteral("宏编排"),QStringLiteral("Lua 脚本"),QStringLiteral("局域网调参")},{"crosshair","color-swatch","keyboard","color-swatch","target","target","keyboard","terminal-2","device-desktop"});body->addWidget(side);
    auto* pageShell=new QWidget;auto* column=new QVBoxLayout(pageShell);column->setContentsMargins(0,0,0,0);column->setSpacing(0);body->addWidget(pageShell,1);
    auto* header=new QWidget;header->setObjectName("contextHeader");header->setFixedHeight(54);auto* hl=new QVBoxLayout(header);hl->setContentsMargins(20,7,20,7);hl->setSpacing(1);
    auto* title=new QLabel(QStringLiteral("瞄准设置"));title->setObjectName("contextTitle");hl->addWidget(title);auto* path=new QLabel(QStringLiteral("控制 / 瞄准设置"));path->setObjectName("contextPath");hl->addWidget(path);column->addWidget(header);
    auto* stack=new QStackedWidget;column->addWidget(stack,1);auto* aim=new AimSettingsPage;stack->addWidget(aim);
    auto* status=new StatusBar;status->setBackend("TRT");outer->addWidget(status);
    shell.resize(1080,720);shell.show();app.processEvents();
    auto* tabs=aim->findChild<QTabWidget*>("aimSettingsGroups");check(tabs&&tabs->count()==5,"five aim tabs with separate recoil page");
    auto* selector=aim->findChild<QComboBox*>("predictionEditingScope");auto* nearEnable=aim->findChild<QCheckBox*>("predictionNearEnabled");
    auto* response=aim->findChild<QDoubleSpinBox*>("predictionResponse");auto* smoothing=aim->findChild<QDoubleSpinBox*>("predictionSmoothing");
    auto editorCard=[](QWidget* w){while(w&&!w->property("predictionEditor").toBool())w=w->parentWidget();return w;};
    check(selector&&selector->count()==4&&editorCard(selector)==editorCard(nearEnable)&&editorCard(selector)==editorCard(response)&&editorCard(selector)==editorCard(smoothing),"single card owns 1x–4x scopes, near enable and shared dynamics");
    check(aim->findChild<QComboBox*>("opticZoomKey")&&aim->findChild<QComboBox*>("opticZoomResetKey")&&!aim->findChild<QDoubleSpinBox*>("predictionX6")&&!aim->findChild<QDoubleSpinBox*>("predictionY8"),"desktop exposes distinct optic bindings and hides archived high optics");
    check(!aim->findChild<QPushButton*>("predictionSelect1")&&!aim->findChild<QDoubleSpinBox*>("predictionNearSmoothing")&&!aim->findChild<QDoubleSpinBox*>("predictionNearResponse"),"removed duplicate edit actions and near dynamics controls");
    const auto runtimeScope=runtime::g_predictionScope.load();selector->setCurrentIndex(1);smoothing->setValue(31);nearEnable->setChecked(false);
    check(config.hotkeys[0].recovered_pid.prediction.scopeSmoothing[1]==31&&config.hotkeys[0].recovered_pid.prediction.nearEnabled[1]==0,"selected multiplier writes only its card values");
    selector->setCurrentIndex(2);check(smoothing->value()==50&&nearEnable->isChecked(),"different multiplier reloads independent values");selector->setCurrentIndex(1);check(smoothing->value()==31&&!nearEnable->isChecked(),"return to multiplier restores edits");
    check(config.hotkeys[0].recovered_pid.prediction.scopeSmoothing[0]==50&&config.hotkeys[1].recovered_pid.prediction.scopeSmoothing[1]==50&&config.hotkeys[0].recovered_secondary_pid.prediction.scopeSmoothing[1]==50&&runtime::g_predictionScope==runtimeScope,"editing selector preserves other scopes/profiles/banks and live scope");
    auto* ballistic=aim->findChild<QWidget*>("ballisticPlans");
    int offset=-1,prediction=-1,recoil=-1;
    for(int i=0;i<tabs->count();++i){
        if(tabs->tabText(i)==QStringLiteral("瞄点偏移"))offset=i;
        if(tabs->tabText(i)==QStringLiteral("预测设置"))prediction=i;
        if(tabs->tabText(i)==QStringLiteral("弹道压枪"))recoil=i;
    }
    check(recoil<0 && !ballistic, "standalone recoil is outside aim tabs");
    auto* mode=aim->findChild<QComboBox*>("aimMode");
    check(mode&&tabs->widget(offset)->isAncestorOf(mode)&&mode->count()==4,
          "hotkey aim source includes ballistic playback while the editor stays in the sidebar");
    QJsonArray rendered;
    auto vector=[&](QWidget* widget,const QString& name){QSvgGenerator generator;generator.setFileName(root+name+".svg");generator.setResolution(96);generator.setSize(widget->size());generator.setViewBox(widget->rect());generator.setTitle(QStringLiteral("Apotheosis 界面布局稿 · ")+name);generator.setDescription(QStringLiteral("实际Qt控件导出的SVG。参数为测试示意值；可作为Figma导入素材，不是云端.fig文件。"));QPainter painter(&generator);widget->render(&painter);painter.end();check(QFileInfo(root+name+".svg").size()>1000,"vector layout exported");
        QSvgRenderer renderer(root+name+".svg");check(renderer.isValid(),"exported SVG parses and renders");QImage preview(widget->size(),QImage::Format_ARGB32);preview.fill(QColor("#111216"));QPainter verify(&preview);renderer.render(&verify);verify.end();check(preview.save(root+name+"-vector.png"),"SVG preview saved");};
    auto capture=[&](const QString& name){app.processEvents();QCoreApplication::sendPostedEvents(nullptr,QEvent::DeferredDelete);check(shell.size()==shell.property("expectedSize").toSize(),"shell retains requested compact size");
        for(auto* scroll:stack->currentWidget()->findChildren<QScrollArea*>())if(scroll->isVisible())check(scroll->horizontalScrollBar()->maximum()==0,"visible settings area has no horizontal overflow");
        check(top->findChild<QPushButton*>("saveBtn")->geometry().right()<top->width(),"save control fits top navigation");
        check(shell.grab().save(root+name+".png"),"actual widget screenshot saved");rendered.append(name);};
    for(auto size:{QSize(940,600),QSize(1080,720),QSize(1440,900)}){
        shell.setProperty("expectedSize",size);shell.resize(size);app.processEvents();
        for(int i=0;i<tabs->count();++i){tabs->setCurrentIndex(i);capture(QStringLiteral("aim-%1-%2").arg(size.width()).arg(i));}
    }
    shell.setProperty("expectedSize",QSize(1080,720));shell.resize(1080,720);tabs->setCurrentIndex(prediction);aim->findChild<QToolButton*>("predictionAdvanced")->setChecked(true);capture("prediction-expanded");vector(&shell,"application-shell");
    auto* predictionScroll=tabs->widget(prediction)->findChild<QScrollArea*>();check(predictionScroll,"prediction outer scroller available");vector(predictionScroll->widget(),"prediction-full-layout");
    tabs->setCurrentIndex(offset);app.processEvents();auto* offsetsScroll=qobject_cast<QScrollArea*>(tabs->widget(offset));check(offsetsScroll,"offset tab has one outer scroller");vector(offsetsScroll->widget(),"offsets-full-layout");
    auto* library = new AimpointRecoilPage;
    stack->addWidget(library);stack->setCurrentWidget(library);side->setCurrentIndex(1);
    title->setText(QStringLiteral("弹道压枪"));path->setText(QStringLiteral("控制 / 弹道压枪"));
    for(auto size:{QSize(940,600),QSize(1080,720),QSize(1440,900)}){
        shell.setProperty("expectedSize",size);shell.resize(size);capture(QStringLiteral("recoil-%1").arg(size.width()));
    }
    for(auto pair:{std::make_pair(QStringLiteral("自动采集"),static_cast<QWidget*>(new AutoCapturePage)),std::make_pair(QStringLiteral("性能统计"),static_cast<QWidget*>(new StatsPage)),std::make_pair(QStringLiteral("目标"),static_cast<QWidget*>(new TargetPage))}){
        stack->addWidget(pair.second);stack->setCurrentWidget(pair.second);title->setText(pair.first);path->setText(QStringLiteral("页面样式检查 / ")+pair.first);
        shell.setProperty("expectedSize",QSize(940,600));shell.resize(940,600);capture(pair.first);
    }
    QFile manifest(root+"rendered-pages.json");check(manifest.open(QIODevice::WriteOnly),"render manifest opens");manifest.write(QJsonDocument(rendered).toJson());shell.close();
}
