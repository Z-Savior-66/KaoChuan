#pragma once
#include "control/recovered_pid.h"
#include <QComboBox>

inline QComboBox* createPidAlgorithmSelector(const QString& prefix, QWidget* parent = nullptr) {
    auto* combo = new QComboBox(parent);
    combo->setObjectName(prefix + "Algorithm");
    combo->addItem(QStringLiteral("经典 PID"), int(control::PidAlgorithm::ClassicTest));
    combo->addItem(QStringLiteral("观测 PID"), int(control::PidAlgorithm::Observed));
    combo->addItem(QStringLiteral("预测 PID"),int(control::PidAlgorithm::PredictiveObserved));
    combo->setToolTip(QStringLiteral("经典 PID 与观测 PID 的参数及运行状态独立。观测 PID 使用单项提前量；预测 PID 使用按倍镜独立的预测设置。"));
    return combo;
}
