#include "pages/WorldModelPage.h"
#include "config/config.h"
#include "config/config_bridge.h"
#include "config/ConfigManager.h"
#include "detector/detection_buffer.h"
#include "depth/depth_worker.h"
#include "runtime/world_state.h"
#include "runtime/inference_geometry.h"
#include "runtime/aim_loop.h"
#include "widgets/CardWidget.h"
#include "widgets/FormKit.h"
#include "widgets/WorldSceneView.h"
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDoubleSpinBox>
#include <QFileDialog>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <chrono>
#include <mutex>

extern Config config;extern std::recursive_mutex configMutex;extern DetectionBuffer detectionBuffer;
namespace {
QLabel* note(const QString& text){auto* w=new QLabel(text);w->setWordWrap(true);w->setStyleSheet("color:#ABA697;font-size:12px;");return w;}
QSpinBox* spin(const char* name,int low,int high,const QString& suffix={}){
    auto* w=new QSpinBox;w->setObjectName(name);w->setRange(low,high);w->setSuffix(suffix);return w;}
QDoubleSpinBox* real(const char* name,double low,double high,double step){
    auto* w=new QDoubleSpinBox;w->setObjectName(name);w->setRange(low,high);w->setDecimals(2);w->setSingleStep(step);return w;}
}
WorldModelPage::WorldModelPage(QWidget* parent):QWidget(parent){
    auto* outer=new QVBoxLayout(this);outer->setContentsMargins(0,0,0,0);
    auto* scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setFrameShape(QFrame::NoFrame);outer->addWidget(scroll);
    auto* content=new QWidget;auto* layout=new QVBoxLayout(content);layout->setContentsMargins(16,16,16,16);layout->setSpacing(14);scroll->setWidget(content);
    auto* modeCard=new CardWidget(QStringLiteral("2D / 3D 世界模型"),QStringLiteral("target"));
    enabled_=new QCheckBox(QStringLiteral("启用目标记忆与转火稳定"));enabled_->setObjectName("worldModelEnabled");
    mode_=new QComboBox;mode_->setObjectName("worldModelMode");mode_->addItems({QStringLiteral("2D · 距离标定与目标记忆"),QStringLiteral("3D · 加入深度模型")});
    modeCard->contentLayout()->addWidget(enabled_);modeCard->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("工作模式"),mode_));
    modeCard->contentLayout()->addWidget(note(QStringLiteral("2D 与 3D 共用目标身份和转火规则。3D 无需按热键或标定即可运行；标定只用于估算米数和距离分段，不限制锁敌距离。")));
    runtimeStatus_=note({});runtimeStatus_->setObjectName("worldRuntimeStatus");modeCard->contentLayout()->addWidget(runtimeStatus_);
    layout->addWidget(modeCard);

    auto* mapping=new CardWidget(QStringLiteral("靶场 / 实战头身对应"),QStringLiteral("target"));
    const char* names[]{"worldTrainingHead","worldTrainingBody","worldCombatHead","worldCombatBody"};
    const QString labels[]{QStringLiteral("靶场头部类别"),QStringLiteral("靶场身体类别"),QStringLiteral("实战头部类别"),QStringLiteral("实战身体类别")};
    for(int i=0;i<4;++i){partClasses_[i]=new QComboBox;partClasses_[i]->setObjectName(names[i]);mapping->contentLayout()->addWidget(FormKit::fieldRow(labels[i],partClasses_[i]));
        connect(partClasses_[i],&QComboBox::currentIndexChanged,this,[this]{commit();});}
    partRatio_=real("worldHeadBodyRatio",.05,.7,.01);
    mapping->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("无配对标定时：头框 / 身框高度"),partRatio_));
    connect(partRatio_,&QDoubleSpinBox::valueChanged,this,[this]{commit();});
    mapping->contentLayout()->addWidget(note(QStringLiteral("只需在靶场标定，实战对应部位复用同一距离参考。所选类别若原为删除，将改为仅识别；不会自动加入瞄准类别。标定同时记录可见头、身体高度，缺少配对样本时按比例近似换算。头身一对一合为一个人，与自瞄融合开关独立。")));
    virtualPerson_=new QCheckBox(QStringLiteral("小目标 / 只有头标时，推测虚拟人物（虚线）"));virtualPerson_->setObjectName("worldVirtualPerson");mapping->contentLayout()->addWidget(virtualPerson_);
    smallHeight_=spin("worldSmallTargetHeight",1,256," px");mapping->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("小目标：框高不超过"),smallHeight_));
    mapping->contentLayout()->addWidget(note(QStringLiteral("最多识别两个头部类别，使用上方靶场头部、实战头部设置。推测的人物以虚线表示并标注“推测”，不会伪造新的检测目标；有完整检测后恢复实线。")));
    connect(virtualPerson_,&QCheckBox::toggled,this,[this]{commit();});connect(smallHeight_,&QSpinBox::valueChanged,this,[this]{commit();});
    layout->addWidget(mapping);

    auto* calibration=new CardWidget(QStringLiteral("最远识别距离标定"),QStringLiteral("target"));
    bank_=new QComboBox;bank_->setObjectName("worldCalibrationBank");bank_->addItems({QStringLiteral("默认参数"),QStringLiteral("第二套参数"),QStringLiteral("开镜参数")});
    classes_=new QComboBox;classes_->setObjectName("worldCalibrationClass");
    meters_=real("worldMaxRange",1,10000,10);meters_->setSuffix(" m");
    calibration->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("标定参数档"),bank_));
    calibration->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("标定类别"),classes_));
    calibration->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("目标实际距离"),meters_));
    calibrate_=new QPushButton(QStringLiteral("采集最远点（2 秒）"));calibrate_->setObjectName("worldRangeCalibrate");
    calibration->contentLayout()->addWidget(calibrate_);calibrationStatus_=note({});calibration->contentLayout()->addWidget(calibrationStatus_);
    calibration->contentLayout()->addWidget(note(QStringLiteral("先启动检测，松开瞄准热键，将一个静止目标放在画面中心。保持倍率和姿态，输入游戏显示的实际米数。默认、第二套、开镜分别采集；更换采集几何或检测模型后重新标定。")));
    layout->addWidget(calibration);

    auto* depthCard=new CardWidget(QStringLiteral("深度推理"),QStringLiteral("cpu"));
    depthControls_=new QWidget;auto* dl=new QVBoxLayout(depthControls_);dl->setContentsMargins(0,0,0,0);
    auto* pathRow=new QWidget;auto* pl=new QHBoxLayout(pathRow);pl->setContentsMargins(0,0,0,0);pl->setSpacing(8);
    model_=new QLineEdit;model_->setObjectName("worldDepthModel");pl->addWidget(model_);
    auto* browse=new QPushButton(QStringLiteral("选择模型…"));FormKit::matchInputHeight(browse,model_);pl->addWidget(browse);
    dl->addWidget(FormKit::fieldRow(QStringLiteral("深度 ONNX / 引擎"),pathRow));
    fps_=spin("worldDepthFps",1,120," FPS");width_=spin("worldDepthWidth",224,1036," px");height_=spin("worldDepthHeight",224,1036," px");
    width_->setSingleStep(14);height_->setSingleStep(14);
    dl->addWidget(FormKit::fieldRow(QStringLiteral("深度推理 FPS 上限"),fps_));
    dl->addWidget(FormKit::fieldRow(QStringLiteral("深度输入宽度"),width_));dl->addWidget(FormKit::fieldRow(QStringLiteral("深度输入高度"),height_));
    fov_=real("worldHorizontalFov",10,150,1);fov_->setSuffix(QStringLiteral(" °"));
    fov_->setToolTip(QStringLiteral("实际送入检测的裁切画面的水平视角，影响 3D 投影；不是瞄准区域 FOV。"));
    dl->addWidget(FormKit::fieldRow(QStringLiteral("画面有效水平视角"),fov_));
    dl->addWidget(note(QStringLiteral("Depth Anything V2 Small 动态模型；宽高自动对齐到 14 的倍数，范围 224–1036。FPS 为上限，实际速度受 GPU 和尺寸影响。首次构建引擎需要等待；检测与控制不等待深度完成。")));
    auto* retry=new QPushButton(QStringLiteral("重新加载深度模型"));dl->addWidget(retry);
    depthCard->contentLayout()->addWidget(depthControls_);status_=note({});status_->setObjectName("worldDepthStatus");depthCard->contentLayout()->addWidget(status_);
    auto* source=new QLabel(QStringLiteral("<a style='color:#D5B56B' href='https://huggingface.co/mtbui2010/depth-anything-v2-small-ONNX'>动态模型来源与输入输出说明</a>"));source->setOpenExternalLinks(true);depthCard->contentLayout()->addWidget(source);
    layout->addWidget(depthCard);

    auto* distanceAim=new CardWidget(QStringLiteral("按距离切换 XY 瞄点"),QStringLiteral("target"));
    distanceAim_=new QCheckBox(QStringLiteral("启用距离分段瞄点"));distanceAim_->setObjectName("worldDistanceAimEnabled");
    auto* distanceBank=new QComboBox;distanceBank->setObjectName("worldDistanceAimBank");
    distanceBank->addItems({QStringLiteral("默认参数"),QStringLiteral("第二套参数"),QStringLiteral("开镜参数")});
    connect(distanceBank,&QComboBox::currentIndexChanged,bank_,&QComboBox::setCurrentIndex);
    connect(bank_,&QComboBox::currentIndexChanged,distanceBank,&QComboBox::setCurrentIndex);
    distanceThreshold_=real("worldDistanceAimThreshold",.1,10000,1);distanceThreshold_->setSuffix(" m");
    nearX_=real("worldNearAimX",0,100,1);nearX_->setSuffix(" %");
    farX_=real("worldFarAimX",0,100,1);farX_->setSuffix(" %");
    nearY_=real("worldNearAimY",-100,300,1);nearY_->setSuffix(" %");
    farY_=real("worldFarAimY",-100,300,1);farY_->setSuffix(" %");
    distanceAim->contentLayout()->addWidget(distanceAim_);
    distanceAim->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("瞄点参数档"),distanceBank));
    distanceAim->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("距离分界（默认 20 m）"),distanceThreshold_));
    distanceAim->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("不大于分界距离 · X"),nearX_));
    distanceAim->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("大于分界距离 · X"),farX_));
    distanceAim->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("不大于分界距离 · Y"),nearY_));
    distanceAim->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("大于分界距离 · Y"),farY_));
    distanceAim->contentLayout()->addWidget(note(QStringLiteral("默认、第二套、开镜分别保存近/远 XY，参数档与上方标定选择同步。X：0%左、100%右；Y：0%底、100%顶，允许超过100%。仅在当前目标有本帧有效米数时生效，距离未知时沿用原瞄点；宏指定部位优先。")));
    distanceClasses_=new QListWidget;distanceClasses_->setObjectName("worldDistanceAimClasses");distanceClasses_->setMaximumHeight(170);
    distanceAim->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("距离分段适用类别（勾选启用）"),distanceClasses_));
    connect(distanceClasses_,&QListWidget::itemChanged,this,[this](QListWidgetItem* item){
        if(loading_)return;{std::lock_guard lock(configMutex);auto& disabled=config.world.distanceAimDisabledClasses;const int id=item->data(Qt::UserRole).toInt();
            disabled.erase(std::remove(disabled.begin(),disabled.end(),id),disabled.end());if(item->checkState()!=Qt::Checked)disabled.push_back(id);}
        ConfigBridge::instance().markDirty();});
    connect(distanceAim_,&QCheckBox::toggled,this,[this]{commit();});
    for(auto* w:{distanceThreshold_,nearY_,farY_,nearX_,farX_})connect(w,&QDoubleSpinBox::valueChanged,this,[this]{commit();});
    layout->addWidget(distanceAim);

    auto* rules=new CardWidget(QStringLiteral("远距离转火规则"),QStringLiteral("target"));
    grace_=spin("worldLostGraceMs",0,1500," ms");confirm_=spin("worldSwitchConfirmMs",0,2000," ms");cooldown_=spin("worldSwitchCooldownMs",0,3000," ms");margin_=real("worldSwitchMargin",0,1,.05);
    rules->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("远距丢失宽限"),grace_));
    rules->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("远距挑战者确认时间"),confirm_));
    rules->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("远距转火保护时间"),cooldown_));
    rules->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("远距最低评分优势"),margin_));
    rules->contentLayout()->addWidget(note(QStringLiteral("近、中距离自动缩短等待；距离未知时采用远距规则。短暂丢失只保留身份，不按旧框继续移动。手动选靶和宏指令优先。")));
    layout->addWidget(rules);
    auto* preview=new CardWidget(QStringLiteral("场景与转火状态"),QStringLiteral("target"));
    showScene_=new QCheckBox(QStringLiteral("显示周围感知预览"));showScene_->setObjectName("worldSceneEnabled");
    preview->contentLayout()->addWidget(showScene_);
    auto* cameras=new QWidget;auto* cl=new QHBoxLayout(cameras);cl->setContentsMargins(0,0,0,0);
    auto* freeCamera=new QPushButton(QStringLiteral("感知视角 · 可旋转"));freeCamera->setObjectName("worldSceneFreeCamera");freeCamera->setCheckable(true);freeCamera->setChecked(true);
    auto* sourceCamera=new QPushButton(QStringLiteral("镜头视角"));sourceCamera->setObjectName("worldSceneSourceCamera");sourceCamera->setCheckable(true);
    auto* cameraGroup=new QButtonGroup(this);cameraGroup->addButton(freeCamera);cameraGroup->addButton(sourceCamera);
    cl->addWidget(freeCamera);cl->addWidget(sourceCamera);cl->addStretch();preview->contentLayout()->addWidget(cameras);
    scene_=new WorldSceneView;preview->contentLayout()->addWidget(scene_);
    preview->contentLayout()->addWidget(note(QStringLiteral("浅色人物为实时目标，金色为锁定；半透明虚线表示短时预测，离开视野或超过 0.45 秒后淡出。预览跟随当前镜头运动，地面与未标定距离为示意。关闭预览只停止绘制。")));
    decision_=note({});preview->contentLayout()->addWidget(decision_);layout->addWidget(preview);layout->addStretch();
    connect(freeCamera,&QPushButton::clicked,this,[this]{scene_->setCameraView(false);});
    connect(sourceCamera,&QPushButton::clicked,this,[this]{scene_->setCameraView(true);});
    connect(showScene_,&QCheckBox::toggled,this,[this](bool value){scene_->setVisible(value);commit();});

    connect(enabled_,&QCheckBox::toggled,this,[this]{commit();});connect(mode_,&QComboBox::currentIndexChanged,this,[this]{commit();});
    for(auto* w:{fps_,grace_,confirm_,cooldown_})connect(w,&QSpinBox::valueChanged,this,[this]{commit();});
    for(auto* w:{width_,height_})connect(w,&QSpinBox::editingFinished,this,[this]{
        width_->setValue(control::depthDimension(width_->value()));height_->setValue(control::depthDimension(height_->value()));commit();});
    for(auto* w:{fov_,margin_})connect(w,&QDoubleSpinBox::valueChanged,this,[this]{commit();});
    connect(model_,&QLineEdit::editingFinished,this,[this]{commit();});
    connect(browse,&QPushButton::clicked,this,[this]{const auto p=QFileDialog::getOpenFileName(this,QStringLiteral("选择动态深度模型"),model_->text(),"Depth model (*.onnx *.engine)");if(!p.isEmpty()){model_->setText(p);commit();}});
    connect(retry,&QPushButton::clicked,this,[]{std::lock_guard lock(configMutex);depth::configure(config.world,runtime::worldContextKey(config),true);});
    connect(bank_,&QComboBox::currentIndexChanged,this,[this]{if(!loading_){sampleClock_.invalidate();{
        QSignalBlocker nearBlock(nearY_),farBlock(farY_),nearXBlock(nearX_),farXBlock(farX_);std::lock_guard lock(configMutex);const int bank=bank_->currentIndex();
        nearX_->setValue(config.world.nearAimX[bank]*100);farX_->setValue(config.world.farAimX[bank]*100);
        meters_->setValue(config.world.references[bank].meters);nearY_->setValue(config.world.nearAimY[bank]*100);farY_->setValue(config.world.farAimY[bank]*100);
    }commit();}});
    connect(calibrate_,&QPushButton::clicked,this,[this]{if(sampling_){sampling_=false;calibrate_->setText(QStringLiteral("采集最远点（2 秒）"));calibrationStatus_->setText(QStringLiteral("已取消标定"));}else beginCalibration();});
    connect(&ConfigManager::instance(),&ConfigManager::configLoaded,this,[this]{sampling_=false;load();});
    auto* timer=new QTimer(this);timer->setInterval(80);connect(timer,&QTimer::timeout,this,[this]{poll();});timer->start();load();
}
void WorldModelPage::load(){
    sampleClock_.invalidate();calibrate_->setText(QStringLiteral("采集最远点（2 秒）"));
    loading_=true;control::WorldSettings c;std::vector<ClassFilterState> classes;
    {std::lock_guard lock(configMutex);c=runtime::worldSettingsFor(config);classes=config.class_filters;}
    enabled_->setChecked(c.enabled);showScene_->setChecked(c.showScene);scene_->setVisible(c.showScene);mode_->setCurrentIndex(c.mode);model_->setText(QString::fromStdString(c.depthModel));
    fps_->setValue(c.depthFps);width_->setValue(c.depthWidth);height_->setValue(c.depthHeight);fov_->setValue(c.horizontalFov);
    grace_->setValue(c.lostGraceMs);confirm_->setValue(c.confirmMs);cooldown_->setValue(c.cooldownMs);margin_->setValue(c.scoreMargin);
    syncClasses();
    const int selected[]{c.trainingHeadClass,c.trainingBodyClass,c.combatHeadClass,c.combatBodyClass};
    for(int i=0;i<4;++i){if(selected[i]>=0&&partClasses_[i]->findData(selected[i])<0)partClasses_[i]->addItem(QStringLiteral("类别 %1").arg(selected[i]),selected[i]);
        partClasses_[i]->setCurrentIndex(std::max(0,partClasses_[i]->findData(selected[i])));}
    partRatio_->setValue(c.headBodyHeightRatio);bank_->setCurrentIndex(c.previewBank);
    virtualPerson_->setChecked(c.inferVirtualPerson);smallHeight_->setValue(c.smallTargetHeight);
    distanceAim_->setChecked(c.distanceAimEnabled);distanceThreshold_->setValue(c.distanceAimThresholdM);
    nearX_->setValue(c.nearAimX[bank_->currentIndex()]*100);farX_->setValue(c.farAimX[bank_->currentIndex()]*100);
    nearY_->setValue(c.nearAimY[bank_->currentIndex()]*100);farY_->setValue(c.farAimY[bank_->currentIndex()]*100);
    meters_->setValue(c.references[bank_->currentIndex()].meters);depthControls_->setEnabled(c.enabled&&c.mode==1);
    loading_=false;
}
void WorldModelPage::commit(){
    if(loading_)return;
    {std::lock_guard lock(configMutex);auto& c=config.world;
        c.enabled=enabled_->isChecked();c.showScene=showScene_->isChecked();c.mode=mode_->currentIndex();c.depthModel=model_->text().trimmed().toStdString();
        c.depthFps=fps_->value();c.depthWidth=control::depthDimension(width_->value());c.depthHeight=control::depthDimension(height_->value());
        c.horizontalFov=fov_->value();c.lostGraceMs=grace_->value();c.confirmMs=confirm_->value();c.cooldownMs=cooldown_->value();c.scoreMargin=margin_->value();
        c.trainingHeadClass=partClasses_[0]->currentData().toInt();c.trainingBodyClass=partClasses_[1]->currentData().toInt();
        c.combatHeadClass=partClasses_[2]->currentData().toInt();c.combatBodyClass=partClasses_[3]->currentData().toInt();
        c.headBodyHeightRatio=partRatio_->value();c.previewBank=bank_->currentIndex();
        c.inferVirtualPerson=virtualPerson_->isChecked();c.smallTargetHeight=smallHeight_->value();
        c.distanceAimEnabled=distanceAim_->isChecked();c.distanceAimThresholdM=distanceThreshold_->value();
        c.nearAimX[bank_->currentIndex()]=nearX_->value()/100.;c.farAimX[bank_->currentIndex()]=farX_->value()/100.;
        c.nearAimY[bank_->currentIndex()]=nearY_->value()/100.;c.farAimY[bank_->currentIndex()]=farY_->value()/100.;
        for(auto& filter:config.class_filters)if(filter.bucket==ClassBucket::Delete&&
            (filter.class_id==c.trainingHeadClass||filter.class_id==c.trainingBodyClass||filter.class_id==c.combatHeadClass||filter.class_id==c.combatBodyClass))filter.bucket=ClassBucket::Filter;
        depth::configure(c,runtime::worldContextKey(config));if(!c.enabled)runtime::publishWorldView({});}
    depthControls_->setEnabled(enabled_->isChecked()&&mode_->currentIndex()==1);ConfigBridge::instance().markDirty();
}
void WorldModelPage::beginCalibration(){
    if(runtime::aim_loop::activeTargetHotkey() >= 0){calibrationStatus_->setText(QStringLiteral("请先松开瞄准热键，再开始标定。"));return;}
    {std::lock_guard lock(configMutex);calibrationContext_=runtime::worldContextKey(config);}
    calibrationBank_=bank_->currentIndex();calibrationMeters_=meters_->value();calibrationClass_=classes_->currentData().toInt();
    if(calibrationClass_>=0){
        {std::lock_guard lock(configMutex);for(auto& filter:config.class_filters)if(filter.class_id==calibrationClass_&&filter.bucket==ClassBucket::Delete)filter.bucket=ClassBucket::Filter;}
        ConfigBridge::instance().markDirty();
    }
    sampling_=true;lastVersion_=-1;totalSamples_=0;heights_.clear();headHeights_.clear();bodyHeights_.clear();sampleClock_.start();calibrate_->setText(QStringLiteral("取消标定"));
}
void WorldModelPage::sampleCalibration(){
    std::string key;control::WorldSettings settings;{std::lock_guard lock(configMutex);key=runtime::worldContextKey(config);settings=runtime::worldSettingsFor(config);}
    if(key!=calibrationContext_||runtime::aim_loop::activeTargetHotkey() >= 0){
        sampling_=false;calibrate_->setText(QStringLiteral("采集最远点（2 秒）"));calibrationStatus_->setText(QStringLiteral("采集配置或热键状态改变，标定已中止。"));return;}
    {std::lock_guard lock(detectionBuffer.mutex);
        if(detectionBuffer.version!=lastVersion_ && !detectionBuffer.staleLocked()){
            lastVersion_=detectionBuffer.version;++totalSamples_;
            const int w=detectionBuffer.frame_context.width,h=detectionBuffer.frame_context.height;
            double best=1e30;int selected=-1,nearby=0;
            for(size_t i=0;i<detectionBuffer.boxes.size();++i){
                if(i>=detectionBuffer.classes.size()||i>=detectionBuffer.confidences.size()||detectionBuffer.confidences[i]<.25)continue;
                if(calibrationClass_>=0&&detectionBuffer.classes[i]!=calibrationClass_)continue;
                const auto& b=detectionBuffer.boxes[i];const double dx=b.x+b.width*.5-w*.5,dy=b.y+b.height*.5-h*.5;
                const double d=std::hypot(dx,dy);if(d<std::min(w,h)*.2){++nearby;if(d<best){best=d;selected=int(i);}}
            }
            // Automatic centre selection may see a paired head/body: prefer its body.
            if(calibrationClass_<0&&nearby==2&&selected>=0){
                for(size_t i=0;i<detectionBuffer.boxes.size();++i)if(i!=size_t(selected)&&i<detectionBuffer.classes.size()&&
                    control::worldPartPair(settings,detectionBuffer.classes[selected],detectionBuffer.classes[i])){
                    const auto a=detectionBuffer.boxes[selected],b=detectionBuffer.boxes[i];
                    const bool selectedHead=control::worldPart(settings,detectionBuffer.classes[selected])==1;
                    if(control::headBodyCost(selectedHead?control::Box{double(a.x),double(a.y),double(a.width),double(a.height)}:control::Box{double(b.x),double(b.y),double(b.width),double(b.height)},
                        selectedHead?control::Box{double(b.x),double(b.y),double(b.width),double(b.height)}:control::Box{double(a.x),double(a.y),double(a.width),double(a.height)})>=0){
                        if(selectedHead)selected=int(i);nearby=1;break;}
                }
            }
            if(selected>=0 && nearby==1 && h>0){
                const auto& b=detectionBuffer.boxes[selected];
                if(calibrationClass_<0)calibrationClass_=detectionBuffer.classes[selected];
                heights_.push_back(double(b.height)/h);
                const int part=control::worldPart(settings,calibrationClass_);
                if(part==1)headHeights_.push_back(double(b.height)/h);
                if(part==2)bodyHeights_.push_back(double(b.height)/h);
                double bestCost=1e30;int paired=-1;
                for(size_t i=0;i<detectionBuffer.boxes.size();++i)if(i!=size_t(selected)&&i<detectionBuffer.classes.size()&&i<detectionBuffer.confidences.size()&&detectionBuffer.confidences[i]>=.25&&
                    control::worldPartPair(settings,calibrationClass_,detectionBuffer.classes[i])){
                    const auto p=detectionBuffer.boxes[i];const control::Box selectedBox{double(b.x),double(b.y),double(b.width),double(b.height)},pairBox{double(p.x),double(p.y),double(p.width),double(p.height)};
                    const double cost=control::headBodyCost(part==1?selectedBox:pairBox,part==2?selectedBox:pairBox);
                    if(cost>=0&&cost<bestCost){bestCost=cost;paired=int(i);}
                }
                if(paired>=0){const double ratio=double(detectionBuffer.boxes[paired].height)/h;if(part==1)bodyHeights_.push_back(ratio);else headHeights_.push_back(ratio);}
            }
        }
    }
    calibrationStatus_->setText(QStringLiteral("采集中 %1 / 2 秒 · 有效样本 %2 / %3").arg(sampleClock_.elapsed()/1000.,0,'f',1).arg(heights_.size()).arg(totalSamples_));
    if(sampleClock_.elapsed()<2000)return;
    sampling_=false;calibrate_->setText(QStringLiteral("采集最远点（2 秒）"));
    if(heights_.size()<8 || heights_.size()<totalSamples_*.8){calibrationStatus_->setText(QStringLiteral("标定失败：需一个清晰、持续可见的中心目标（至少 8 个样本，检出率 ≥80%）。"));return;}
    std::sort(heights_.begin(),heights_.end());const double median=heights_[heights_.size()/2];
    if((heights_[heights_.size()*3/4]-heights_[heights_.size()/4])/median>.15){calibrationStatus_->setText(QStringLiteral("标定失败：框尺寸变化过大，请固定姿态和倍率。"));return;}
    {std::lock_guard lock(configMutex);auto& r=config.world.references[calibrationBank_];
        r={calibrationMeters_,median,calibrationClass_,calibrationContext_};depth::configure(config.world,calibrationContext_);}
    {std::lock_guard lock(configMutex);auto& r=config.world.references[calibrationBank_];
        const auto medianPart=[](std::vector<double>& values){if(values.size()<8)return 0.;std::sort(values.begin(),values.end());const double m=values[values.size()/2];return (values[values.size()*3/4]-values[values.size()/4])/m<=.15?m:0.;};
        r.headHeightRatio=medianPart(headHeights_);r.bodyHeightRatio=medianPart(bodyHeights_);}
    ConfigBridge::instance().markDirty();calibrationStatus_->setText(QStringLiteral("标定完成：%1 m · 类别 %2 · %3 个样本").arg(calibrationMeters_).arg(calibrationClass_).arg(heights_.size()));
}
void WorldModelPage::poll(){
    bank_->setEnabled(!sampling_);classes_->setEnabled(!sampling_);meters_->setEnabled(!sampling_);
    if(!sampling_)syncClasses();
    if(sampling_)sampleCalibration();
    else if(!sampleClock_.isValid()){
        control::RangeReference ref;std::string key;{std::lock_guard lock(configMutex);ref=config.world.references[bank_->currentIndex()];key=runtime::worldContextKey(config);}
        calibrationStatus_->setText(ref.valid()&&ref.context==key?QStringLiteral("已标定：%1 m · 类别 %2").arg(ref.meters).arg(ref.classId):QStringLiteral("当前参数档尚未标定，或标定与当前采集配置不匹配。"));
    }
    const auto state=depth::status();const auto statusText=QStringLiteral("%1\n实际 %2 FPS · 推理 %3 ms · 已完成 %4 帧 · 当前阶段 %5 秒").arg(QString::fromStdString(state.message)).arg(state.actualFps,0,'f',1).arg(state.inferenceMs,0,'f',1).arg(state.completed).arg(state.phaseSeconds,0,'f',1);
    status_->setText(statusText);runtimeStatus_->setText(statusText);
    const QString color=state.phase==depth::Phase::Error?"#ef8b83":state.phase==depth::Phase::Running?"#7bd3a8":"#D5B56B";
    runtimeStatus_->setStyleSheet(QStringLiteral("color:%1;font-size:13px;font-weight:600;").arg(color));
    auto view=runtime::readWorldView();
    const auto nowUs=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if(nowUs-view.timeUs>1500000){view={};view.reason="等待检测画面（无需按瞄准热键）";}
    if(enabled_->isChecked()&&view.timeUs>0){
        const auto visible=std::count_if(view.targets.begin(),view.targets.end(),[](const auto& t){return t.observed;});
        const QString perception=QStringLiteral("%1 感知运行中 · %2 个实测目标").arg(mode_->currentIndex()==1?"3D":"2D").arg(visible);
        runtimeStatus_->setText(perception+(mode_->currentIndex()==1?"\n"+statusText:QString{}));
        if(mode_->currentIndex()==0)runtimeStatus_->setStyleSheet(QStringLiteral("color:#7bd3a8;font-size:13px;font-weight:600;"));
    }
    decision_->setText(QStringLiteral("锁定 ID %1 · 挑战者 ID %2 · 确认剩余 %3 ms · 丢失宽限剩余 %4 ms\n%5").arg(view.lockedId).arg(view.challengerId).arg(view.confirmRemainingMs).arg(view.graceRemainingMs).arg(QString::fromStdString(view.reason)));
    if(showScene_->isChecked()){
        control::WorldSettings settings;int resolution,height;{std::lock_guard lock(configMutex);settings=config.world;resolution=config.detection_resolution;height=runtime::detectionSize(resolution,config.adaptive_inference_size).height;}
        const auto map=depth::latest();const bool fresh=map&&nowUs-map->capturedUs>=0&&nowUs-map->capturedUs<1500000;
        const int w=view.sourceWidth>0?view.sourceWidth:resolution,h=view.sourceHeight>0?view.sourceHeight:height;
        scene_->setScene(std::move(view),settings,fresh,w,h);
    }
}
void WorldModelPage::syncClasses(){
    std::vector<ClassFilterState> entries;control::WorldSettings settings;
    {std::lock_guard lock(configMutex);entries=config.class_filters;settings=config.world;}
    {QSignalBlocker block(distanceClasses_);bool rebuild=distanceClasses_->count()!=int(entries.size());
        for(int i=0;!rebuild&&i<int(entries.size());++i)rebuild=distanceClasses_->item(i)->data(Qt::UserRole).toInt()!=entries[i].class_id;
        if(rebuild){distanceClasses_->clear();for(const auto& entry:entries){auto* item=new QListWidgetItem(distanceClasses_);
            item->setData(Qt::UserRole,entry.class_id);item->setFlags(item->flags()|Qt::ItemIsUserCheckable);}}
        for(int i=0;i<int(entries.size());++i){auto* item=distanceClasses_->item(i);item->setText(QStringLiteral("%1 · %2").arg(entries[i].class_id).arg(QString::fromStdString(entries[i].class_name)));
            item->setCheckState(settings.distanceAimForClass(entries[i].class_id)?Qt::Checked:Qt::Unchecked);}}

    std::vector<QComboBox*> combos{classes_};for(auto* combo:partClasses_)combos.push_back(combo);
    for(auto* combo:combos){
        QStringList expected;for(const auto& e:entries)expected<<QStringLiteral("%1 · %2").arg(e.class_id).arg(QString::fromStdString(e.class_name));
        bool changed=combo->count()<int(entries.size()+1);
        for(size_t i=0;!changed&&i<entries.size();++i)changed=combo->itemData(int(i)+1).toInt()!=entries[i].class_id||combo->itemText(int(i)+1)!=expected[int(i)];
        if(!changed)continue;
        const int selected=combo->count()?combo->currentData().toInt():-1;QSignalBlocker block(combo);
        combo->clear();combo->addItem(combo==classes_?QStringLiteral("自动选择中心附近目标"):QStringLiteral("未设置"),-1);
        for(size_t i=0;i<entries.size();++i)combo->addItem(expected[int(i)],entries[i].class_id);
        if(selected>=0&&combo->findData(selected)<0)combo->addItem(QStringLiteral("类别 %1").arg(selected),selected);
        combo->setCurrentIndex(std::max(0,combo->findData(selected)));
    }
}
