#include "PredictionPage.h"
#include "config/config.h"
#include "config/ConfigManager.h"
#include "config/config_bridge.h"
#include "runtime/prediction_scope.h"
#include "runtime/aim_loop.h"
#include "detector/detection_buffer.h"
#include "widgets/CardWidget.h"
#include "widgets/FormKit.h"
#include "widgets/MacroUiCommon.h"
#include "runtime/optic_recognition.h"
#include <QComboBox>
#include <QCheckBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QShowEvent>
#include <QStandardItemModel>
#include <QSignalBlocker>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWheelEvent>
#include <mutex>
#include <chrono>
#include <iomanip>
#include <sstream>
extern Config config;extern std::recursive_mutex configMutex;extern DetectionBuffer detectionBuffer;
namespace {
class PredictionSpin final:public QDoubleSpinBox{
public:using QDoubleSpinBox::QDoubleSpinBox;
protected:void wheelEvent(QWheelEvent* e)override{e->ignore();}
};
QDoubleSpinBox* number(const QString& name,double high,double step,int decimals=3){
    auto* s=new PredictionSpin;s->setObjectName(name);s->setRange(0,high);s->setSingleStep(step);s->setDecimals(decimals);return s;
}
}
PredictionPage::PredictionPage(QWidget* parent):QWidget(parent){
    auto* outer=new QVBoxLayout(this);outer->setContentsMargins(0,0,0,0);
    auto* scroll=new QScrollArea;scroll->setWidgetResizable(true);scroll->setFrameShape(QFrame::NoFrame);outer->addWidget(scroll);
    auto* content=new QWidget;scroll->setWidget(content);auto* layout=new QVBoxLayout(content);layout->setContentsMargins(16,16,16,16);layout->setSpacing(14);
    auto* selection=new CardWidget(QStringLiteral("预测与倍镜识别"),QStringLiteral("target"));
    profile_=new QComboBox;profile_->setObjectName("predictionProfile");
    bank_=new QComboBox;bank_->setObjectName("predictionBank");bank_->addItems({QStringLiteral("默认参数"),QStringLiteral("第二套参数"),QStringLiteral("开镜参数")});
    selection->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("瞄准热键组"),profile_));
    selection->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("参数档"),bank_));
    useObserved_=new QPushButton(QStringLiteral("使用预测 PID"));useObserved_->setObjectName("predictionUseObserved");selection->contentLayout()->addWidget(useObserved_);
    mode_=new QComboBox;mode_->setObjectName("predictionMode");mode_->addItems({QStringLiteral("关闭"),QStringLiteral("开启"),QStringLiteral("开启，排除 1 倍")});
    trigger_=new QComboBox;trigger_->setObjectName("predictionTrigger");trigger_->addItems({QStringLiteral("随瞄准热键"),QStringLiteral("仅开镜时"),QStringLiteral("仅开火时"),QStringLiteral("开镜或开火时")});
    auto* behavior=new QHBoxLayout;behavior->setSpacing(16);
    behavior->addWidget(FormKit::fieldRow(QStringLiteral("预测开关"),mode_),1);
    behavior->addWidget(FormKit::fieldRow(QStringLiteral("触发方式"),trigger_),1);selection->contentLayout()->addLayout(behavior);
    opticAuto_=new QCheckBox(QStringLiteral("自动识别开镜倍镜"));opticAuto_->setObjectName("opticAutoEnabled");
    opticAuto_->setToolTip(QStringLiteral("开镜确认镜型后记住倍率。1–2 倍圆镜读取枪身下方字样，2–4 倍镜读取右侧字样。字样稳定后才校准档位。腰射或关闭自动识别时使用 1 倍参数。"));
    opticListener_=new QCheckBox(QStringLiteral("监听变倍镜热键"));opticListener_->setObjectName("opticZoomListener");
    opticListener_->setToolTip(QStringLiteral("切换键绑定游戏里的变倍键。1–2 和 2–4 倍镜开镜时按一下切换，关镜后记住档位。归位键把 2–4 倍镜的程序档位设为 2 倍。"));
    auto* optics=new QHBoxLayout;optics->addWidget(opticAuto_,1);optics->addWidget(opticListener_,1);selection->contentLayout()->addLayout(optics);
    opticAdsEnabled_=new QCheckBox(QStringLiteral("指定开镜键"));
    opticAdsEnabled_->setObjectName("opticAdsKeyEnabled");
    const auto adsTip=QStringLiteral("绑定游戏里的开镜键，并选择相同的操作方式。点按时按一次开始识镜，再按一次回到 1×。长按时按住识镜，松开回到 1×。");
    opticAdsEnabled_->setToolTip(adsTip);
    selection->contentLayout()->addWidget(opticAdsEnabled_);
    opticAdsKey_=macro_ui::keyCombo(true,true);
    opticAdsKey_->setObjectName("opticAdsKey");
    for (const auto& wheel : macros::wheelKeys()) opticAdsKey_->removeItem(opticAdsKey_->findData(QString::fromLatin1(wheel.id)));
    opticAdsMode_=new QComboBox;
    opticAdsMode_->setObjectName("opticAdsKeyMode");
    opticAdsMode_->addItems({QStringLiteral("长按"),QStringLiteral("点按")});
    opticAdsKey_->setToolTip(adsTip);
    opticAdsMode_->setToolTip(adsTip);
    auto* adsFields=new QHBoxLayout;
    adsFields->addWidget(FormKit::fieldRow(QStringLiteral("游戏内开镜键"),opticAdsKey_),1);
    adsFields->addWidget(FormKit::fieldRow(QStringLiteral("开镜方式"),opticAdsMode_),1);
    selection->contentLayout()->addLayout(adsFields);
    opticKey_=macro_ui::keyCombo(true,true);opticKey_->setObjectName("opticZoomKey");
    opticResetKey_=macro_ui::keyCombo(true,true);opticResetKey_->setObjectName("opticZoomResetKey");
    opticResetKey_->setToolTip(QStringLiteral("归位键将程序记录的 2–4 倍档位设为 2 倍，关镜时也可以按。游戏内倍率需同步到 2 倍。同一按键时归位优先。"));
    selection->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("游戏内变倍键"),opticKey_));
    selection->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("2–4 倍归位键"),opticResetKey_));
    opticStatus_=new QLabel;opticStatus_->setObjectName("opticRecognitionStatus");opticStatus_->setWordWrap(true);opticStatus_->setProperty("class","hint");selection->contentLayout()->addWidget(opticStatus_);
    auto opticChanged=[this] {
        if (loading_) return;
        {
            std::lock_guard lock(configMutex);
            config.optic_auto_enabled=opticAuto_->isChecked();
            config.optic_ads_key_enabled=opticAdsEnabled_->isChecked();
            config.optic_ads_key_toggle=opticAdsMode_->currentIndex()==1;
            config.optic_ads_key=macro_ui::currentKey(opticAdsKey_);
            config.optic_zoom_listener_enabled=opticListener_->isChecked();
            config.optic_zoom_key=macro_ui::currentKey(opticKey_);
            config.optic_zoom_reset_key=macro_ui::currentKey(opticResetKey_);
        }
        ConfigBridge::instance().markDirty();
        refreshScope();
    };
    connect(opticAdsEnabled_,&QCheckBox::toggled,this,opticChanged);
    connect(opticAdsKey_,qOverload<int>(&QComboBox::currentIndexChanged),this,opticChanged);
    connect(opticAdsMode_,qOverload<int>(&QComboBox::currentIndexChanged),this,opticChanged);
    connect(opticAuto_,&QCheckBox::toggled,this,opticChanged);connect(opticListener_,&QCheckBox::toggled,this,opticChanged);connect(opticKey_,qOverload<int>(&QComboBox::currentIndexChanged),this,opticChanged);
    connect(opticResetKey_,qOverload<int>(&QComboBox::currentIndexChanged),this,opticChanged);
    layout->addWidget(selection);

    auto* response=new CardWidget(QStringLiteral("倍率预测设置"),QStringLiteral("adjustments"));response->setProperty("predictionEditor",true);
    editingScopeCombo_=new QComboBox;editingScopeCombo_->setObjectName("predictionEditingScope");
    for(int i=0;i<control::activePredictionScopes;++i)editingScopeCombo_->addItem(QStringLiteral("%1 倍").arg(control::predictionMagnifications[i]));
    editingScopeCombo_->setToolTip(QStringLiteral("选择要修改的倍率。下方启用、变向、平滑和近距离设置按倍率独立保存；不会切换游戏或运行时的倍率。"));
    response->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("当前修改倍率"),editingScopeCombo_));
    scopeEnabled_=new QCheckBox(QStringLiteral("启用本倍率提前量"));scopeEnabled_->setObjectName("predictionScopeEnabled");
    nearEnabled_=new QCheckBox(QStringLiteral("近距离启用提前量"));nearEnabled_->setObjectName("predictionNearEnabled");
    nearEnabled_->setToolTip(QStringLiteral("关闭后，在所选倍率的近处参考附近逐渐收小到零；远处仍使用本倍率提前量。需要有效近远参考。近远共用本倍率的变向灵敏度和构建平滑。"));
    auto* enabledRow=new QHBoxLayout;enabledRow->addWidget(scopeEnabled_,1);enabledRow->addWidget(nearEnabled_,1);response->contentLayout()->addLayout(enabledRow);
    smoothing_=number("predictionSmoothing",100,1,0);response_=number("predictionResponse",100,1,0);
    auto* dynamics=new QHBoxLayout;dynamics->setSpacing(16);
    dynamics->addWidget(FormKit::fieldRow(QStringLiteral("变向灵敏度"),response_),1);
    dynamics->addWidget(FormKit::fieldRow(QStringLiteral("提前量构建平滑"),smoothing_),1);response->contentLayout()->addLayout(dynamics);
    auto* advanced=new QToolButton;advanced->setObjectName("predictionAdvanced");advanced->setText(QStringLiteral("近远参考与减量"));advanced->setCheckable(true);advanced->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);advanced->setArrowType(Qt::RightArrow);response->contentLayout()->addWidget(advanced,0,Qt::AlignLeft);
    auto* distance=new QWidget;distance->setObjectName("predictionDistance");auto* dl=new QVBoxLayout(distance);dl->setContentsMargins(0,4,0,0);dl->setSpacing(10);
    reduction_=number("predictionNearReduction",100,1,0);reduction_->setSuffix(" %");
    near_=number("predictionNearSize",100,.5,3);near_->setSuffix(QStringLiteral(" % 画高"));far_=number("predictionFarSize",100,.5,3);far_->setSuffix(QStringLiteral(" % 画高"));
    sampleNear_=new QPushButton(QStringLiteral("取样（2 秒）"));sampleNear_->setObjectName("predictionSampleNear");sampleFar_=new QPushButton(QStringLiteral("取样（2 秒）"));sampleFar_->setObjectName("predictionSampleFar");
    const auto sampleRow=[](QDoubleSpinBox* value,QPushButton* button){auto* row=new QWidget;auto* line=new QHBoxLayout(row);line->setContentsMargins(0,0,0,0);line->setSpacing(8);line->addWidget(value,1);line->addWidget(button);return row;};
    dl->addWidget(FormKit::fieldRow(QStringLiteral("近处减量"),reduction_));
    dl->addWidget(FormKit::fieldRow(QStringLiteral("近处参考"),sampleRow(near_,sampleNear_)));
    dl->addWidget(FormKit::fieldRow(QStringLiteral("远处参考"),sampleRow(far_,sampleFar_)));
    distance->hide();response->contentLayout()->addWidget(distance);
    validation_=new QLabel;validation_->setWordWrap(true);validation_->setObjectName("predictionValidation");validation_->setProperty("class","hint");response->contentLayout()->addWidget(validation_);
    connect(advanced,&QToolButton::toggled,this,[distance,advanced](bool open){distance->setVisible(open);advanced->setArrowType(open?Qt::DownArrow:Qt::RightArrow);});layout->addWidget(response);

    auto* magnification=new CardWidget(QStringLiteral("倍镜提前量"),QStringLiteral("crosshair"));
    auto* grid=new QGridLayout;grid->setColumnStretch(1,1);grid->setColumnStretch(2,1);grid->setHorizontalSpacing(16);grid->setVerticalSpacing(8);
    const QString headers[]{QStringLiteral("倍率"),QStringLiteral("横向 X"),QStringLiteral("纵向 Y")};for(int c=0;c<3;++c){auto* title=new QLabel(headers[c]);title->setProperty("class","secondary");grid->addWidget(title,0,c);}
    for(int i=0;i<control::activePredictionScopes;++i){const int m=control::predictionMagnifications[i];
        scopeLabels_[i]=new QLabel(QStringLiteral("%1 倍").arg(m));scopeLabels_[i]->setObjectName("predictionScopeLabel");grid->addWidget(scopeLabels_[i],i+1,0);
        x_[i]=number(QString("predictionX%1").arg(m),control::kMaxPredictionStrength,.005);y_[i]=number(QString("predictionY%1").arg(m),control::kMaxPredictionStrength,.005);
        x_[i]->setToolTip(QStringLiteral("%1 倍横向提前强度，0关闭。只改变瞄点外推，不修改P、FF和跟随补偿。允许0～100。").arg(m));y_[i]->setToolTip(QStringLiteral("%1 倍纵向提前强度，0关闭。Y轴屏蔽和弱化优先；允许0～100。").arg(m));
        grid->addWidget(x_[i],i+1,1);grid->addWidget(y_[i],i+1,2);connect(x_[i],&QDoubleSpinBox::valueChanged,this,[this]{commit();});connect(y_[i],&QDoubleSpinBox::valueChanged,this,[this]{commit();});
    }
    magnification->contentLayout()->addLayout(grid);layout->addWidget(magnification);layout->addStretch();
    connect(editingScopeCombo_,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int i){if(loading_)return;if(sampling_)stopSampling(QStringLiteral("倍率已改变，取样已取消。"));editingScope_=std::clamp(i,0,control::activePredictionScopes-1);scope_=-1;refreshScope();});
    for(auto* combo:{mode_,trigger_})connect(combo,&QComboBox::currentIndexChanged,this,[this]{commit();});
    for(auto* spin:{smoothing_,response_,reduction_})connect(spin,&QDoubleSpinBox::valueChanged,this,[this]{commit();});for(auto* c:{scopeEnabled_,nearEnabled_})connect(c,&QCheckBox::toggled,this,[this]{commit();});
    connect(near_,&QDoubleSpinBox::valueChanged,this,[this]{referenceEdit_=0;commit();referenceEdit_=-1;});connect(far_,&QDoubleSpinBox::valueChanged,this,[this]{referenceEdit_=1;commit();referenceEdit_=-1;});
    connect(sampleNear_,&QPushButton::clicked,this,[this]{beginSampling(true);});connect(sampleFar_,&QPushButton::clicked,this,[this]{beginSampling(false);});
    connect(profile_,&QComboBox::currentIndexChanged,this,[this]{if(!loading_)reloadParameters();});connect(bank_,&QComboBox::currentIndexChanged,this,[this]{if(!loading_)reloadParameters();});
    connect(useObserved_,&QPushButton::clicked,this,[this]{{std::lock_guard lock(configMutex);const int i=profile_->currentData().toInt();if(profile_->currentIndex()<0||i<0||i>=int(config.hotkeys.size()))return;auto& h=config.hotkeys[i];auto& active=hotkey_pid::active(h,bank_->currentIndex());active=h.pid_parameters[bank_->currentIndex()].select(active,int(control::PidAlgorithm::PredictiveObserved));}ConfigBridge::instance().markDirty();reloadParameters();});
    connect(&ConfigManager::instance(),&ConfigManager::configLoaded,this,&PredictionPage::reloadFromRuntime);auto* timer=new QTimer(this);timer->setInterval(100);connect(timer,&QTimer::timeout,this,[this]{if(sampling_)pollSampling();if(isVisible())refreshScope();});timer->start();reloadFromRuntime();
}

void PredictionPage::setContext(int index,int bank){
    embedded_=true;reloadFromRuntime();loading_=true;
    profile_->setCurrentIndex(profile_->findData(index));profile_->parentWidget()->hide();useObserved_->hide();
    {std::lock_guard<std::recursive_mutex> lock(configMutex);
        if(index>=0&&index<int(config.hotkeys.size()))if(auto* model=qobject_cast<QStandardItemModel*>(bank_->model()))
            for(int i=0;i<3;++i)if(auto* item=model->item(i))item->setEnabled(hotkey_pid::active(config.hotkeys[index],i).algorithm==4);
    }
    if(bank>=0)bank_->setCurrentIndex(bank);
    loading_=false;reloadParameters();
}
void PredictionPage::showEvent(QShowEvent* event){QWidget::showEvent(event);reloadFromRuntime();}
void PredictionPage::hideEvent(QHideEvent* event){if(sampling_)stopSampling(QStringLiteral("已取消取样。"));QWidget::hideEvent(event);}
void PredictionPage::reloadFromRuntime(){
    if(sampling_)stopSampling(QStringLiteral("配置已切换，取样已取消。"));
    loading_=true;const int previous=profile_->currentIndex()<0?ConfigManager::instance().crosshairEditHotkey():profile_->currentData().toInt();
    {std::lock_guard<std::recursive_mutex> lock(configMutex);profile_->clear();for(int i=0;i<int(config.hotkeys.size());++i){const auto& h=config.hotkeys[i];profile_->addItem(QString::fromStdString(h.group+" / "+h.name),i);}}
    profile_->setCurrentIndex(std::max(0,profile_->findData(previous)));loading_=false;reloadParameters();
}
void PredictionPage::reloadParameters(){
    loading_=true;
    {
        std::lock_guard lock(configMutex);
        opticAuto_->setChecked(config.optic_auto_enabled);
        opticAdsEnabled_->setChecked(config.optic_ads_key_enabled);
        opticAdsMode_->setCurrentIndex(config.optic_ads_key_toggle?1:0);
        macro_ui::setKey(opticAdsKey_,config.optic_ads_key);
        opticListener_->setChecked(config.optic_zoom_listener_enabled);
        macro_ui::setKey(opticKey_,config.optic_zoom_key);
        macro_ui::setKey(opticResetKey_,config.optic_zoom_reset_key);
    }
    {std::lock_guard<std::recursive_mutex> lock(configMutex);const int index=profile_->currentData().toInt();
        if(profile_->currentIndex()<0||index<0||index>=int(config.hotkeys.size())){setEnabled(false);loading_=false;return;}
        setEnabled(true);const auto& h=config.hotkeys[index];const auto store=hotkey_pid::snapshot(h,bank_->currentIndex());const auto& p=store.algorithms[int(control::PidAlgorithm::PredictiveObserved)];const auto& f=p.prediction;
        useObserved_->setVisible(!embedded_&&hotkey_pid::active(h,bank_->currentIndex()).algorithm!=int(control::PidAlgorithm::PredictiveObserved));
        mode_->setCurrentIndex(int(f.mode));trigger_->setCurrentIndex(int(f.trigger));smoothing_->setValue(f.smoothing);response_->setValue(f.response);reduction_->setValue(f.nearReduction);
        for(int i=0;i<control::activePredictionScopes;++i){x_[i]->setValue(f.x[i]==-1?p.leadHalfBox:f.x[i]);y_[i]->setValue(f.y[i]);}scope_=-1;
    }
    loading_=false;refreshScope();
}
void PredictionPage::refreshScope(){
    opticAdsEnabled_->setEnabled(opticAuto_->isChecked());
    opticAdsKey_->setEnabled(opticAdsEnabled_->isEnabled()&&opticAdsEnabled_->isChecked());
    opticAdsMode_->setEnabled(opticAdsKey_->isEnabled());
    opticListener_->setEnabled(opticAuto_->isChecked());opticKey_->setEnabled(opticAuto_->isChecked()&&opticListener_->isChecked());
    opticResetKey_->setEnabled(opticKey_->isEnabled());
    const auto optic=runtime::optics::snapshot();
    if(!opticAuto_->isChecked())opticStatus_->setText(QStringLiteral("自动识别已关闭 · 运行固定使用1倍参数"));
    else if(opticAdsEnabled_->isChecked()&&!optic.boundAdsActive)
        opticStatus_->setText(macro_ui::currentKey(opticAdsKey_).empty()
            ?QStringLiteral("请选择开镜键 · 当前使用 1×")
            :QStringLiteral("等待开镜键 · 当前使用 1×"));
    else if(optic.selection.confirmed){
        QString status=QStringLiteral("已记住 %1×").arg(control::predictionMagnifications[optic.selection.scope]);
        if(optic.selection.kind==control::OpticKind::Variable12){
            status+=optic.selection.readoutSynced?QStringLiteral(" · 下方字样已校准"):QStringLiteral(" · 1–2 倍圆镜");
            if(optic.zoomSourceDepth>0)status+=QStringLiteral(" · 字样向下采样 %1 px").arg(optic.zoomSourceDepth);
        }else if(optic.selection.kind==control::OpticKind::Variable24){
            status+=optic.selection.readoutSynced?QStringLiteral(" · 字样已校准"):QStringLiteral(" · 2–4 倍镜");
            if(optic.zoomSourceWidth>0)status+=QStringLiteral(" · 字样采样宽 %1 px").arg(optic.zoomSourceWidth);
        }
        opticStatus_->setText(status);
    }else if(optic.selection.kind!=control::OpticKind::Unknown)opticStatus_->setText(QStringLiteral("当前狙击镜暂不支持 · 保留跟随"));
    else opticStatus_->setText(QStringLiteral("等待首次开镜确认倍率"));
    const int selected=std::clamp(editingScope_,0,control::activePredictionScopes-1);if(scope_==selected)return;
    {const QSignalBlocker guard(editingScopeCombo_);editingScopeCombo_->setCurrentIndex(selected);}
    for(int i=0;i<control::activePredictionScopes;++i)scopeLabels_[i]->setStyleSheet(i==selected?QStringLiteral("color:#D5B56B;font-weight:600;"):QStringLiteral("color:#A9ABB2;"));
    const bool wasLoading=loading_;loading_=true;scope_=selected;
    {std::lock_guard<std::recursive_mutex> lock(configMutex);const int index=profile_->currentData().toInt();if(profile_->currentIndex()>=0&&index>=0&&index<int(config.hotkeys.size())){
        const auto p=hotkey_pid::snapshot(config.hotkeys[index],bank_->currentIndex()).algorithms[int(control::PidAlgorithm::PredictiveObserved)];near_->setValue(p.prediction.nearSize[scope_]);far_->setValue(p.prediction.farSize[scope_]);
        auto f=p.prediction;control::upgradePrediction(f);
        smoothing_->setValue(f.scopeSmoothing[scope_]);response_->setValue(f.scopeResponse[scope_]);
        reduction_->setValue(f.scopeReduction[scope_]);scopeEnabled_->setChecked(f.enabled[scope_]>=.5);nearEnabled_->setChecked(f.nearEnabled[scope_]>=.5);}}
    loading_=wasLoading;
}
void PredictionPage::commit(){
    if(loading_)return;validation_->clear();
    if(reduction_->value()>0&&near_->value()>0&&far_->value()>0&&near_->value()<=far_->value()){validation_->setText(QStringLiteral("近处参考尺寸需要大于远处参考尺寸。"));return;}
    {std::lock_guard<std::recursive_mutex> lock(configMutex);const int index=profile_->currentData().toInt();if(profile_->currentIndex()<0||index<0||index>=int(config.hotkeys.size()))return;
        auto& h=config.hotkeys[index];auto saved=hotkey_pid::snapshot(h,bank_->currentIndex());auto& p=saved.algorithms[int(control::PidAlgorithm::PredictiveObserved)];auto& f=p.prediction;
        control::upgradePrediction(f);f.mode=float(mode_->currentIndex());f.trigger=float(trigger_->currentIndex());
        if(scope_>=0){f.scopeSmoothing[scope_]=float(smoothing_->value());f.scopeResponse[scope_]=float(response_->value());
            f.scopeReduction[scope_]=float(reduction_->value());f.enabled[scope_]=scopeEnabled_->isChecked()?1:0;f.nearEnabled[scope_]=nearEnabled_->isChecked()?1:0;}
        for(int i=0;i<control::activePredictionScopes;++i){f.x[i]=float(x_[i]->value());f.y[i]=float(y_[i]->value());}
        if(scope_>=0&&referenceEdit_==0){f.nearSize[scope_]=float(near_->value());f.nearClass[scope_]=-1;}
        if(scope_>=0&&referenceEdit_==1){f.farSize[scope_]=float(far_->value());f.farClass[scope_]=-1;}
        auto& active=hotkey_pid::active(h,bank_->currentIndex());if(active.algorithm==int(control::PidAlgorithm::PredictiveObserved))active=p;h.pid_parameters[bank_->currentIndex()]=saved;
    }
    ConfigBridge::instance().markDirty();
}
std::string PredictionPage::samplingContext()const{
    std::lock_guard<std::recursive_mutex> lock(configMutex);
    const int index=profile_->currentData().toInt();
    if(profile_->currentIndex()<0||index<0||index>=int(config.hotkeys.size()))return {};
    const auto& h=config.hotkeys[index];std::ostringstream s;
    for(const auto& value:{config.ai_model,config.capture_source,config.capture_device,config.capture_device_api,
        config.capture_format,config.capture_stream_url,config.capture_ndi_source,config.capture_l2_device,config.capture_dxgi_output,config.capture_wgc_target,h.name,h.group})s<<std::quoted(value);
    s<<config.capture_width<<','<<config.capture_height<<','<<config.detection_resolution<<','<<config.adaptive_inference_size<<','<<config.confidence_threshold<<','<<config.optic_auto_enabled<<','<<config.optic_zoom_listener_enabled<<std::quoted(config.optic_zoom_key)<<std::quoted(config.optic_zoom_reset_key);
    s<<config.optic_ads_key_enabled<<','<<config.optic_ads_key_toggle<<std::quoted(config.optic_ads_key);
    for(const auto& c:h.aim_classes)s<<'|'<<c.class_id<<':'<<c.min_conf;
    return s.str();
}
void PredictionPage::beginSampling(bool near){
    if(sampling_){stopSampling(QStringLiteral("已取消取样。"));return;}
    if(runtime::aim_loop::activeTargetHotkey()>=0){validation_->setText(QStringLiteral("请先松开瞄准热键，再取样。"));return;}
    samplingProfile_=profile_->currentData().toInt();samplingBank_=bank_->currentIndex();samplingScope_=std::clamp(editingScope_,0,control::activePredictionScopes-1);
    std::vector<int> priority;
    {std::lock_guard<std::recursive_mutex> lock(configMutex);
        if(profile_->currentIndex()<0||samplingProfile_<0||samplingProfile_>=int(config.hotkeys.size()))return;
        const auto& h=config.hotkeys[samplingProfile_];
        samplingParameters_=hotkey_pid::snapshot(h,samplingBank_).algorithms[int(control::PidAlgorithm::PredictiveObserved)].prediction;
        for(const auto& c:h.aim_classes)priority.push_back(c.class_id);
    }
    samplingContext_=samplingContext();samplingNear_=near;
    {std::lock_guard<std::mutex> lock(detectionBuffer.mutex);sampler_.begin(detectionBuffer.version,detectionBuffer.frame_context.captured_ns,std::move(priority));}
    samplingStartedNs_=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    sampling_=true;setProperty("predictionSampling",true);samplingClock_.start();
    profile_->setEnabled(false);bank_->setEnabled(false);near_->setEnabled(false);far_->setEnabled(false);
    editingScopeCombo_->setEnabled(false);
    sampleNear_->setEnabled(near);sampleFar_->setEnabled(!near);
    (near?sampleNear_:sampleFar_)->setText(QStringLiteral("取消取样"));
    validation_->setText(QStringLiteral("保持一个清晰、完整的中心目标，正在取样 2 秒…"));
}
void PredictionPage::stopSampling(const QString& message){
    sampling_=false;setProperty("predictionSampling",false);
    profile_->setEnabled(true);bank_->setEnabled(true);near_->setEnabled(true);far_->setEnabled(true);
    editingScopeCombo_->setEnabled(true);
    sampleNear_->setEnabled(true);sampleFar_->setEnabled(true);
    sampleNear_->setText(QStringLiteral("取样（2 秒）"));sampleFar_->setText(QStringLiteral("取样（2 秒）"));
    reloadParameters();
    validation_->setText(message);
}
void PredictionPage::pollSampling(){
    if(!sampling_)return;
    const auto unchanged=[&]{
        std::lock_guard<std::recursive_mutex> lock(configMutex);
        return samplingProfile_>=0&&samplingProfile_<int(config.hotkeys.size())&&
            profile_->currentData().toInt()==samplingProfile_&&bank_->currentIndex()==samplingBank_&&
            editingScope_==samplingScope_&&samplingContext()==samplingContext_&&
            hotkey_pid::snapshot(config.hotkeys[samplingProfile_],samplingBank_).algorithms[int(control::PidAlgorithm::PredictiveObserved)].prediction==samplingParameters_;
    };
    if(!unchanged()||runtime::aim_loop::activeTargetHotkey()>=0){stopSampling(QStringLiteral("设置、倍率或瞄准状态改变，取样已取消。"));return;}
    int version;runtime::FrameContext frame;std::vector<control::Candidate> candidates;
    const auto nowNs=std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    {std::lock_guard<std::mutex> lock(detectionBuffer.mutex);version=detectionBuffer.version;frame=detectionBuffer.frame_context;
        if(!detectionBuffer.staleLocked()&&frame.captured_ns>=samplingStartedNs_&&nowNs>=frame.captured_ns&&nowNs-frame.captured_ns<=600000000){
            for(size_t i=0;i<detectionBuffer.boxes.size()&&i<detectionBuffer.classes.size()&&i<detectionBuffer.confidences.size();++i){
                control::Box box;
                if(i<detectionBuffer.precise_boxes.size()){const auto& b=detectionBuffer.precise_boxes[i];box={b.x,b.y,b.width,b.height};}
                else {const auto& b=detectionBuffer.boxes[i];box={double(b.x),double(b.y),double(b.width),double(b.height)};}
                candidates.push_back({box,detectionBuffer.classes[i],detectionBuffer.confidences[i]});
            }
        }else frame.captured_ns=0;
    }
    if(frame.captured_ns>0&&frame.aimActive){stopSampling(QStringLiteral("请松开瞄准热键后重新取样。"));return;}
    if(frame.captured_ns>0){
        {std::lock_guard<std::recursive_mutex> lock(configMutex);const auto& h=config.hotkeys[samplingProfile_];
            std::erase_if(candidates,[&](const auto& c){const auto rule=std::find_if(h.aim_classes.begin(),h.aim_classes.end(),[&](const auto& a){return a.class_id==c.classId;});
                return (!h.aim_classes.empty()&&rule==h.aim_classes.end())||c.confidence<std::max(.25,double(rule!=h.aim_classes.end()&&rule->min_conf>0?rule->min_conf:config.confidence_threshold));});
        }
        sampler_.observe(version,frame.captured_ns,frame.width,frame.height,candidates);
    }
    const auto result=sampler_.result();
    if(result.error==control::PredictionReferenceSampler::Result::GeometryChanged){stopSampling(QStringLiteral("采集尺寸改变，取样已取消。"));return;}
    validation_->setText(QStringLiteral("取样 %1 / 2 秒 · 有效样本 %2 / %3").arg(samplingClock_.elapsed()/1000.,0,'f',1).arg(result.samples).arg(result.total));
    if(samplingClock_.elapsed()<2000)return;
    if(!result.valid||nowNs-sampler_.lastCaptured()>600000000){
        stopSampling(result.error==control::PredictionReferenceSampler::Result::Unstable
            ?QStringLiteral("取样失败：框尺寸变化过大，请保持姿态和倍率。")
            :QStringLiteral("取样失败：需要一个持续可见、完整的中心目标（至少 8 个样本、有效率 80%）。"));return;
    }
    if(!unchanged()){stopSampling(QStringLiteral("配置已改变，取样已取消。"));return;}
    QString error;
    {std::lock_guard<std::recursive_mutex> lock(configMutex);
        auto& h=config.hotkeys[samplingProfile_];auto saved=hotkey_pid::snapshot(h,samplingBank_);
        auto& p=saved.algorithms[int(control::PidAlgorithm::PredictiveObserved)];auto& f=p.prediction;const int i=samplingScope_;
        const double other=samplingNear_?f.farSize[i]:f.nearSize[i],otherClass=samplingNear_?f.farClass[i]:f.nearClass[i];
        if(other>0&&otherClass>=0&&otherClass!=result.classId)error=QStringLiteral("取样失败：近远参考需使用同一类别；更换类别时请先将另一参考清零。");
        else if(other>0&&(samplingNear_?result.percent<=other:result.percent>=other))error=QStringLiteral("取样失败：近处框高必须大于远处框高，原值已保留。");
        else if(unchanged()){
            (samplingNear_?f.nearSize[i]:f.farSize[i])=float(result.percent);
            (samplingNear_?f.nearClass[i]:f.farClass[i])=float(result.classId);
            auto& active=hotkey_pid::active(h,samplingBank_);if(active.algorithm==int(control::PidAlgorithm::PredictiveObserved))active=p;
            h.pid_parameters[samplingBank_]=saved;
        }else error=QStringLiteral("配置已改变，取样已取消。");
    }
    if(!error.isEmpty()){stopSampling(error);return;}
    loading_=true;(samplingNear_?near_:far_)->setValue(result.percent);loading_=false;
    stopSampling(QStringLiteral("%1取样完成：%2% 画高 · 类别 %3 · %4 个样本")
        .arg(samplingNear_?QStringLiteral("近处"):QStringLiteral("远处")).arg(result.percent,0,'f',3).arg(result.classId).arg(result.samples));
    ConfigBridge::instance().markDirty();
}
