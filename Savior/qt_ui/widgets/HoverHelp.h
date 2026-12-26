#pragma once
#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QHelpEvent>
#include <QSpinBox>
#include <QToolTip>
#include <limits>
namespace hover_help {
inline QString description(const QString& label,QWidget* widget){
    const std::pair<const char*,const char*> entries[]={
        {"比例","越大越快修正位置误差；过大会过冲或摆动。"},
        {"积分","累积持续误差，帮助消除偏差；过大会在换向后继续拉动。"},
        {"微分","抑制误差快速变化；过大可能放大检测噪声。"},
        {"前馈","按估计目标速度补充跟随输出；应先完成鼠标换算和响应延迟标定。"},
        {"提前量","沿目标运动方向外推瞄点。0关闭，越大外推越多；不代表真实弹道飞行秒数。"},
        {"平滑","越大越平稳，也越慢跟随变化；不会修改P或FF系数。"},
        {"变向","越大越快响应持续运动变化，也更容易跟随噪声；不直接清空提前量。"},
        {"死区","范围内停止微小修正，减少静止抖动；过大可能留下跟随偏差。"},
        {"置信度","低于阈值的检测不会用于此条件；过高可能漏掉远处或遮挡的目标。"},
        {"冷却","上一轮结束后等待，再允许下一轮触发；精度受新图像间隔限制。"},
        {"延迟","满足条件后等待的时间；0表示不额外等待。"},
        {"瞄点","识别框内的瞄准位置，随目标框移动；不是固定屏幕坐标。"},
        {"取样","保持同倍率、同类别的完整目标稳定可见；成功才替换参考，失败保留原值。"}
    };
    QString help;
    for(const auto& entry:entries)if(label.contains(QString::fromUtf8(entry.first))){help=QString::fromUtf8(entry.second);break;}
    // 无明确说明的控件不生成泛化占位提示。
    if(help.isEmpty())return {};
    if(auto* s=qobject_cast<QDoubleSpinBox*>(widget))help+=QStringLiteral("\n范围：%1 ～ %2%3；每步 %4。").arg(s->minimum()).arg(s->maximum()).arg(s->suffix()).arg(s->singleStep());
    else if(auto* s=qobject_cast<QSpinBox*>(widget))help+=QStringLiteral("\n范围：%1 ～ %2%3。").arg(s->minimum()).arg(s->maximum()).arg(s->suffix());
    return label+"\n"+help;
}
inline void fill(QWidget* widget,const QString& label){
    if(!widget)return;
    if(widget->toolTip().isEmpty()){
        const QString text=description(label,widget);
        if(!text.isEmpty())widget->setToolTip(text);
    }
    if(!widget->toolTip().isEmpty())widget->setToolTipDuration(std::numeric_limits<int>::max());
}
class Policy final:public QObject{
public:using QObject::QObject;
    bool eventFilter(QObject* obj,QEvent* event)override{
        auto* widget=qobject_cast<QWidget*>(obj);if(!widget)return false;
        if(event->type()==QEvent::ToolTip){
            auto* source=widget;
            while(source&&source->toolTip().isEmpty())
                source=source->parentWidget();
            if(source&&!source->toolTip().isEmpty()){
                auto* help=static_cast<QHelpEvent*>(event);
                QToolTip::showText(help->globalPos(),source->toolTip(),widget,widget->rect(),std::numeric_limits<int>::max());
                return true;
            }
            QToolTip::hideText();
            event->ignore();
            return true;
        }
        if(event->type()==QEvent::Leave)QToolTip::hideText();
        return false;
    }
};
inline void install(){static bool done=false;if(!done&&qApp){qApp->installEventFilter(new Policy(qApp));done=true;}}
}
