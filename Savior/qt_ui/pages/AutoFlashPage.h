#pragma once

#include <QWidget>
#include <vector>

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QSpinBox;
class QLabel;
class QVBoxLayout;

class AutoFlashPage : public QWidget {
public:
    explicit AutoFlashPage(QWidget* parent = nullptr);

private:
    void refresh();
    void commit();
    void refreshArea();
    // 按瞄准类别单独设阈值的行：每行 = 类别下拉 + 面积 % + 删除。
    void rebuildRuleRows();
    QWidget* addRuleRow(int classId, double areaPercent, int confirmationMs);
    void commitRules();
    void updateRuleControls();

    QCheckBox* enabled_ = nullptr;
    QDoubleSpinBox* area_ = nullptr;
    QComboBox* key_ = nullptr;
    QSpinBox* pressMs_ = nullptr;
    QSpinBox* cooldownMs_ = nullptr;
    QSpinBox* confirmationMs_ = nullptr;
    QComboBox* mode_ = nullptr;
    int editingMode_ = 0;
    QLabel* currentArea_ = nullptr;
    QLabel* ruleSummary_ = nullptr;
    QVBoxLayout* ruleLayout_ = nullptr;
    std::vector<QWidget*> ruleRows_;
};
