#pragma once
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QLabel>
#include <QStringList>
#include <QVBoxLayout>
#include <QWheelEvent>

class BallisticSpinBox : public QDoubleSpinBox {
public: using QDoubleSpinBox::QDoubleSpinBox;
protected: void wheelEvent(QWheelEvent* event) override { event->ignore(); }
};
struct BallisticControlField {
    const char* suffix; const char* label; double maximum,value,step; int row,column;
};
inline constexpr BallisticControlField ballisticControlFields[]{
    {"BallisticStrength","提前量",5,1,.005,0,0},
    {"BallisticMaxTime","预测上限（ms）",2000,750,10,1,0},
    {"BallisticMaxOffset","偏移上限（%）",100,50,1,2,0},
    {"BallisticStrengthY","提前量",5,1,.005,0,1},
    {"BallisticMaxTimeY","预测上限（ms）",2000,750,10,1,1},
    {"BallisticMaxOffsetY","偏移上限（%）",100,50,1,2,1},
};
inline QWidget* createBallisticControls(const QString& prefix,QWidget* parent=nullptr){
    auto* panel=new QWidget(parent);panel->setObjectName(prefix+"BallisticPanel");
    auto* grid=new QGridLayout(panel);grid->setContentsMargins(0,0,0,0);grid->setHorizontalSpacing(16);
    for(int axis=0;axis<2;++axis){
        auto* column=new QWidget(panel);auto* form=new QFormLayout(column);form->setContentsMargins(0,0,0,0);
        form->addRow(new QLabel(axis?QStringLiteral("纵向 Y"):QStringLiteral("横向 X")));
        for(const auto& field:ballisticControlFields)if(field.column==axis){
            auto* spin=new BallisticSpinBox(column);spin->setObjectName(prefix+field.suffix);
            spin->setRange(0,field.maximum);spin->setDecimals(3);spin->setSingleStep(field.step);spin->setValue(field.value);
            form->addRow(QString::fromUtf8(field.label),spin);
            form->setRowVisible(spin,field.row==0);
        }
        grid->addWidget(column,0,axis);grid->setColumnStretch(axis,1);
    }
    return panel;
}
inline QString ballisticStatusText(double ms,double requested,double applied,double limit,int flags,double requestedY=0,double appliedY=0,double limitY=0,double msY=-1){
    QStringList reasons;
    if(flags&1)reasons<<QStringLiteral("X 预测时间触顶");
    if(flags&256)reasons<<QStringLiteral("Y 预测时间触顶");
    if(flags&2)reasons<<QStringLiteral("偏移触顶");
    if(flags&4)reasons<<QStringLiteral("框高不稳定/裁切：沿用已有尺度，尚无尺度时等待");
    if(flags&8)reasons<<QStringLiteral("运动低可信：连续平滑，不强制清零");
    if(flags&16)reasons<<QStringLiteral("Y 偏移触顶");
    if(flags&32)reasons<<QStringLiteral("Y 运动低可信：连续平滑");
    if(flags&64)reasons<<QStringLiteral("P 响应稳定限制生效");
    if(flags&128)reasons<<QStringLiteral("FF 已补足观测速度");
    if(reasons.isEmpty())reasons<<QStringLiteral("未触及限制");
    return QStringLiteral("X 预测 %1 ms · 需求 %2 / 当前 %3 / 上限 ±%4 px\nY 需求 %5 / 当前 %6 / 上限 ±%7 px · 预测 %8 ms\n%9")
        .arg(ms,0,'f',1).arg(requested,0,'f',1).arg(applied,0,'f',1).arg(limit,0,'f',1)
        .arg(requestedY,0,'f',1).arg(appliedY,0,'f',1).arg(limitY,0,'f',1).arg(msY<0?ms:msY,0,'f',1).arg(reasons.join(QStringLiteral(" / ")));
}
