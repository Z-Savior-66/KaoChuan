#pragma once
#include "AimRegionEditor.h"
#include "FormKit.h"
#include "config/config_bridge.h"
#include "config/config.h"
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTabBar>
#include <QVBoxLayout>
#include <mutex>
extern Config config;
extern std::recursive_mutex configMutex;

inline void showAimRegionSettings(QWidget* parent,int ri){
    HotkeyProfile profile;
    {std::lock_guard lock(configMutex);if(ri<0||ri>=int(config.hotkeys.size()))return;profile=config.hotkeys[ri];}
    QDialog dialog(parent);dialog.setObjectName("classAimRegionsDialog");
    dialog.setWindowTitle(QStringLiteral("多区域瞄点与概率 · %1").arg(QString::fromStdString(profile.name)));dialog.resize(940,760);
    auto* layout=new QVBoxLayout(&dialog);
    auto* head=new QComboBox;head->setObjectName("aimRegionHeadClass");
    auto* body=new QComboBox;body->setObjectName("aimRegionBodyClass");
    for(auto* combo:{head,body}){
        combo->addItem(QStringLiteral("未指定，请选择当前热键的瞄准类别"),-1);
        for(const auto& ac:profile.aim_classes){
            QString name=QStringLiteral("class_%1").arg(ac.class_id);
            {std::lock_guard lock(configMutex);for(const auto& cf:config.class_filters)if(cf.class_id==ac.class_id&&!cf.class_name.empty())name=QString::fromUtf8(cf.class_name.c_str());}
            combo->addItem(QStringLiteral("[%1] %2").arg(ac.class_id).arg(name),ac.class_id);
        }
    }
    head->setCurrentIndex(std::max(0,head->findData(profile.ctl_region_head_class)));
    body->setCurrentIndex(std::max(0,body->findData(profile.ctl_region_body_class)));
    layout->addWidget(FormKit::fieldRow(QStringLiteral("头部类别"),head));
    layout->addWidget(FormKit::fieldRow(QStringLiteral("身体类别"),body));
    auto* hint=new QLabel;hint->setObjectName("aimRegionRoleHint");hint->setWordWrap(true);layout->addWidget(hint);
    auto* role=new QTabBar;role->setObjectName("aimRegionRole");
    role->setStyleSheet("QTabBar::tab{background:#24262b;color:#c8c3b8;border:1px solid #3c3c3e;padding:7px 14px;min-height:18px;}"
        "QTabBar::tab:selected{background:#4a3e28;color:#f0d393;border-color:#b99b5d;}QTabBar::tab:hover{color:#f0d393;}");
    role->addTab(QStringLiteral("头部区域"));role->addTab(QStringLiteral("身体区域（包含头部）"));
    role->setCurrentIndex(profile.ctl_region_head_class<0?1:0);layout->addWidget(role);
    auto* center=new QPushButton(QStringLiteral("固定为当前类别中心点"));center->setObjectName("aimRegionCenter");layout->addWidget(center);
    auto* editor=new AimRegionEditor;layout->addWidget(editor);
    auto* timing=new QHBoxLayout;layout->addLayout(timing);
    auto* delay=new QSpinBox;delay->setObjectName("aimRegionSwitchDelay");delay->setRange(0,60000);delay->setSuffix(" ms");delay->setValue(profile.ctl_region_switch_delay_ms);
    delay->setToolTip(QStringLiteral("抵达区域后等待多久再次按概率抽取。0：同一目标保持初始区域。"));
    auto* speed=new QDoubleSpinBox;speed->setObjectName("aimRegionSwitchSpeed");speed->setRange(1,1000);speed->setSuffix(QStringLiteral(" %框/秒"));speed->setValue(profile.ctl_region_switch_speed_percent);
    timing->addWidget(new QLabel(QStringLiteral("区域切换延迟")));timing->addWidget(delay);
    timing->addWidget(new QLabel(QStringLiteral("切换移动速度")));timing->addWidget(speed);timing->addStretch();
    auto currentClass=[&]{return (role->currentIndex()==0?head:body)->currentData().toInt();};
    bool refreshing=false;
    auto reload=[&]{
        refreshing=true;std::lock_guard lock(configMutex);
        if(ri<0||ri>=int(config.hotkeys.size())){refreshing=false;return;}
        const auto& hk=config.hotkeys[ri];const int id=currentClass();const bool headRole=role->currentIndex()==0;
        const auto found=std::find_if(hk.aim_classes.begin(),hk.aim_classes.end(),[&](const auto& ac){return ac.class_id==id;});
        const bool assigned=id>=0&&found!=hk.aim_classes.end();
        editor->setHeadOnly(headRole);
        editor->load(assigned?found->regions_enabled:false,assigned?found->regions:(headRole?std::vector<control::AimRegion>{{.5,.5,0,100}}:hk.ctl_regions));
        editor->setEnabled(assigned);center->setEnabled(assigned);
        hint->setText(assigned?
            (headRole?QStringLiteral("当前只配置头部检测框内的区域；头部默认中心点。"):
                      QStringLiteral("当前配置全身检测框内的区域，允许包含头部。")):
            (hk.ctl_region_class_mode?QStringLiteral("请先选择这一部位对应的类别。未指定的类别不使用多区域瞄点。"):
             QStringLiteral("旧方案目前沿用原多区域设置。选择头部/身体类别后分别配置，两套区域和概率独立保存。")));
        refreshing=false;
    };
    auto assign=[&](bool headRole){
        if(refreshing)return;
        {std::lock_guard lock(configMutex);if(ri<0||ri>=int(config.hotkeys.size()))return;
            auto& hk=config.hotkeys[ri];auto* combo=headRole?head:body;auto* other=headRole?body:head;const int id=combo->currentData().toInt();
            hk.ctl_region_class_mode=true;
            (headRole?hk.ctl_region_head_class:hk.ctl_region_body_class)=id;
            if(id>=0&&other->currentData().toInt()==id){
                const QSignalBlocker block(other);other->setCurrentIndex(0);
                (headRole?hk.ctl_region_body_class:hk.ctl_region_head_class)=-1;
            }
            for(auto& ac:hk.aim_classes)if(ac.class_id==id){
                if(!ac.regions_override){
                    ac.regions=headRole?std::vector<control::AimRegion>{{.5,.5,0,100}}:hk.ctl_regions;
                    ac.regions_enabled=headRole||hk.ctl_regions_enabled;
                }
                ac.regions_override=true;break;
            }
        }
        ConfigBridge::instance().markDirty();reload();
    };
    QObject::connect(head,&QComboBox::currentIndexChanged,&dialog,[&]{assign(true);});
    QObject::connect(body,&QComboBox::currentIndexChanged,&dialog,[&]{assign(false);});
    QObject::connect(role,&QTabBar::currentChanged,&dialog,[&]{reload();});
    QObject::connect(center,&QPushButton::clicked,&dialog,[&]{
        {std::lock_guard lock(configMutex);if(ri<0||ri>=int(config.hotkeys.size()))return;
            for(auto& ac:config.hotkeys[ri].aim_classes)if(ac.class_id==currentClass()){
                ac.regions_override=ac.regions_enabled=true;ac.regions={{.5,.5,0.,100.}};break;}}
        ConfigBridge::instance().markDirty();reload();
    });
    editor->onChanged=[&](bool enabled,const std::vector<control::AimRegion>& regions){
        if(refreshing)return;
        {std::lock_guard lock(configMutex);if(ri<0||ri>=int(config.hotkeys.size()))return;
            for(auto& ac:config.hotkeys[ri].aim_classes)if(ac.class_id==currentClass()){
                ac.regions_override=true;ac.regions_enabled=enabled;ac.regions=regions;break;}}
        ConfigBridge::instance().markDirty();
    };
    auto saveTiming=[&]{if(refreshing)return;
        {std::lock_guard lock(configMutex);if(ri<0||ri>=int(config.hotkeys.size()))return;
            config.hotkeys[ri].ctl_region_switch_delay_ms=delay->value();config.hotkeys[ri].ctl_region_switch_speed_percent=speed->value();}
        ConfigBridge::instance().markDirty();};
    QObject::connect(delay,&QSpinBox::valueChanged,&dialog,[&]{saveTiming();});
    QObject::connect(speed,&QDoubleSpinBox::valueChanged,&dialog,[&]{saveTiming();});reload();
    auto* close=new QPushButton(QStringLiteral("完成"));layout->addWidget(close);
    QObject::connect(close,&QPushButton::clicked,&dialog,&QDialog::accept);dialog.exec();
}
