#pragma once

#include <QString>

class QWidget;
class QPushButton;
class QSlider;
class QSpinBox;
class QDoubleSpinBox;
class ToggleSwitch;

namespace FormKit {

QWidget* sliderRow(const QString& label, int min, int max, int value,
                   QSlider*& sliderOut, QSpinBox*& spinOut,
                   const QString& suffix = QString());

QWidget* sliderRowD(const QString& label, double min, double max, double value,
                    double step, int decimals,
                    QSlider*& sliderOut, QDoubleSpinBox*& spinOut,
                    const QString& suffix = QString());

QWidget* fieldRow(const QString& label, QWidget* control);
// Opt in to shrinking/wrapping labels without moving fields or changing columns.
void fitFieldLabels(QWidget* container);

QWidget* toggleRow(const QString& label, bool checked, ToggleSwitch*& toggleOut);

// 使输入框旁的浏览/刷新按钮保持与对应输入框完全一致的高度与圆角；square=true 时保持等宽高图标按钮。
void matchInputHeight(QPushButton* button, QWidget* input, bool square = false);

}
