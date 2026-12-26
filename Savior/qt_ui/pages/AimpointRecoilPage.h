#pragma once

#include <QWidget>
#include <QStringList>
#include "config/config.h"

class QCheckBox;
class QComboBox;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

class AimpointRecoilPage : public QWidget {
public:
    explicit AimpointRecoilPage(QWidget* parent = nullptr);
    void refresh();

protected:
    void showEvent(QShowEvent* event) override;

private:
    std::string currentId() const;
    bool selectId(const std::string& id);
    void refreshPlans(bool preferActive = false);
    HotkeyProfile* currentHotkey() const;
    void filterPlans();
    void updateSelection();
    void editGlobal();
    void editBinding();
    void editPlan(const std::string& id, bool copy = false);
    void deletePlan();
    void importFiles();
    void copySteps();
    void pasteSteps();
    void addProfiles(std::vector<AimpointRecoilProfile> profiles, QStringList errors);

    QComboBox* hotkeys_ = nullptr;
    QCheckBox* enabled_ = nullptr;
    QCheckBox* requireAim_ = nullptr;
    QLineEdit* search_ = nullptr;
    QTableWidget* plans_ = nullptr;
    QLabel* summary_ = nullptr;
    QPushButton* binding_ = nullptr;
    QPushButton* edit_ = nullptr;
    QPushButton* remove_ = nullptr;
    QPushButton* copy_ = nullptr;
};
