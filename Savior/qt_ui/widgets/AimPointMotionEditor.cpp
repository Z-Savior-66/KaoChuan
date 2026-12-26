#include "AimPointMotionEditor.h"
#include "FormKit.h"
#include "control/anchor.h"
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QLabel>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QWheelEvent>

namespace {
class MotionSpeedSpin : public QDoubleSpinBox {
public:using QDoubleSpinBox::QDoubleSpinBox;
protected:void wheelEvent(QWheelEvent* event)override{event->ignore();}
};
}
AimPointMotionEditor::AimPointMotionEditor(QWidget* parent):QWidget(parent){
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(8);
    mode_=new QComboBox;mode_->setObjectName("aimPointMotionMode");
    mode_->addItems({tr("关闭（保持原有锁点逻辑）"),tr("上下移动（Y）"),tr("左右移动（X）"),tr("上下左右移动（XY）")});
    mode_->setToolTip(tr("在当前热键的类别 X/Y 区间内持续平滑换点；多区域模式留在本次抽中的区域。\n"
        "上下移动会优先于 Y 轴就近锁点；移动轴不使用 XY 轴死区，关闭后恢复原设置。\n"
        "区间上下限相同时，该轴保持固定；程序轴解锁及宏指定部位仍优先。"));
    layout->addWidget(FormKit::fieldRow(tr("区间内平滑随机移动"),mode_));
    speed_=new MotionSpeedSpin;speed_->setObjectName("aimPointMotionSpeed");speed_->setRange(1,200);
    speed_->setDecimals(1);speed_->setSingleStep(5);speed_->setSuffix(tr(" % 区间/秒"));speed_->setValue(25);
    speed_->setToolTip(tr("移动轴的最大速度，按各自区间宽度或高度计算。数值越大，移动越快。\n"
        "换点时平滑加减速，短距离也保留过渡时间；不同帧率使用相同时间进度。"));
    speedRow_=FormKit::fieldRow(tr("最大移动速度"),speed_);speedRow_->setObjectName("aimPointMotionSpeedRow");layout->addWidget(speedRow_);
    connect(mode_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this]{changed();});
    connect(speed_,QOverload<double>::of(&QDoubleSpinBox::valueChanged),this,[this]{changed();});
    load(0,25);
}
void AimPointMotionEditor::load(int mode,double speedPercent){
    const QSignalBlocker a(mode_),b(speed_);mode_->setCurrentIndex(control::cleanAimMotionMode(mode));
    speed_->setValue(control::cleanAimMotionSpeed(speedPercent));speedRow_->setEnabled(mode_->currentIndex()!=0);
}
void AimPointMotionEditor::changed(){
    speedRow_->setEnabled(mode_->currentIndex()!=0);
    if(onChanged)onChanged(mode_->currentIndex(),speed_->value());
}
