#pragma once
#include <QWidget>
#include <functional>
class QComboBox;
class QDoubleSpinBox;

class AimPointMotionEditor : public QWidget {
    Q_OBJECT
public:
    explicit AimPointMotionEditor(QWidget* parent=nullptr);
    void load(int mode,double speedPercent);
    std::function<void(int,double)> onChanged;
private:
    void changed();
    QComboBox* mode_{};
    QDoubleSpinBox* speed_{};
    QWidget* speedRow_{};
};
