#pragma once
#include <QWidget>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QLabel>
#include <QSignalBlocker>
#include <QWheelEvent>
#include <functional>
#include "config/config.h"

// Keeps each unit's stored range intact when switching the editor's unit.
class AimOffsetEditor : public QWidget {
    class Spin : public QDoubleSpinBox {
    public: using QDoubleSpinBox::QDoubleSpinBox;
    protected: void wheelEvent(QWheelEvent* e) override { e->ignore(); }
    };
    HotkeyAimClass values_;
    QComboBox* mode_;
    std::array<Spin*,4> spins_{}; // X min/max, Y min/max.
    void display() {
        const bool pixels=values_.offset_mode==1;
        const std::array<double,4> v=pixels?std::array<double,4>{values_.pixel_x_min,values_.pixel_x_max,values_.pixel_y_min,values_.pixel_y_max}:
            std::array<double,4>{values_.x_offset,values_.x_offset_max,values_.y_offset,values_.y_offset_max};
        const QSignalBlocker blocker(mode_);mode_->setCurrentIndex(pixels?1:0);
        for(int i=0;i<4;++i){const QSignalBlocker guard(spins_[i]);
            spins_[i]->setRange(pixels?-4096.:(i<2?0.:-1.),pixels?4096.:(i<2?1.:3.));
            spins_[i]->setSingleStep(pixels?1.:.01);spins_[i]->setDecimals(pixels?2:3);
            spins_[i]->setSuffix(pixels?QStringLiteral(" px"):QString());spins_[i]->setValue(v[i]);
            spins_[i]->setToolTip(pixels?QStringLiteral("相对识别框中心的像素距离：X 正数向右，Y 正数向上。上下限相同为固定偏移；不同则在区间内取点。目标框缩放不会放大像素值。多区域和世界距离瞄点启用时沿用其优先级。"):
                (i<2?QStringLiteral("按框宽比例取点：0=左侧，0.5=中心，1=右侧。相同上下限为固定点；不同则在区间内取点。"):
                 QStringLiteral("按框高比例取点：0=底部，0.5=中心，1=顶部，允许 -1 到 3。相同上下限为固定点；不同则在区间内取点。")));
        }
    }
    void edit(int index) {
        const int other=index^1;auto* a=spins_[index];auto* b=spins_[other];
        if((index%2==0&&a->value()>b->value())||(index%2==1&&a->value()<b->value())){const QSignalBlocker guard(b);b->setValue(a->value());}
        if(values_.offset_mode==1){values_.pixel_x_min=spins_[0]->value();values_.pixel_x_max=spins_[1]->value();values_.pixel_y_min=spins_[2]->value();values_.pixel_y_max=spins_[3]->value();}
        else {values_.x_offset=float(spins_[0]->value());values_.x_offset_max=float(spins_[1]->value());values_.y_offset=float(spins_[2]->value());values_.y_offset_max=float(spins_[3]->value());}
        if(onChanged)onChanged(values_);
    }
public:
    std::function<void(const HotkeyAimClass&)> onChanged;
    explicit AimOffsetEditor(QWidget* parent=nullptr):QWidget(parent) {
        auto* grid=new QGridLayout(this);grid->setContentsMargins(0,0,0,0);grid->setHorizontalSpacing(8);
        grid->setColumnStretch(1,1);grid->setColumnStretch(3,1);
        mode_=new QComboBox;mode_->setObjectName("offsetMode");mode_->addItems({QStringLiteral("按比例"),QStringLiteral("按像素")});
        mode_->setToolTip(QStringLiteral("切换 XY 瞄点的单位。比例随框宽高缩放；像素以框中心为零点。两种模式各自保存数值，切换不会换算或覆盖另一套。"));
        grid->addWidget(new QLabel(QStringLiteral("XY 偏移模式")),0,0);grid->addWidget(mode_,0,1,1,3);
        for(int axis=0;axis<2;++axis){grid->addWidget(new QLabel(axis==0?QStringLiteral("瞄点 X"):QStringLiteral("瞄点 Y")),axis+1,0);
            for(int end=0;end<2;++end){const int i=axis*2+end;spins_[i]=new Spin;spins_[i]->setMinimumWidth(96);spins_[i]->setMinimumHeight(30);
                spins_[i]->setObjectName(QStringList{"offsetXMin","offsetXMax","offsetYMin","offsetYMax"}[i]);grid->addWidget(spins_[i],axis+1,end?3:1);
                connect(spins_[i],qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this,i](double){edit(i);});}
            grid->addWidget(new QLabel(QStringLiteral("—")),axis+1,2);
        }
        connect(mode_,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int index){values_.offset_mode=index==1?1:0;display();if(onChanged)onChanged(values_);});
        display();
    }
    void load(const HotkeyAimClass& value){values_=value;display();}
};
