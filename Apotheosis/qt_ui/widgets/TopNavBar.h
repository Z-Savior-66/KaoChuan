#pragma once

#include <QStringList>
#include <QWidget>

class QButtonGroup;
class QComboBox;
class QHBoxLayout;
class QPushButton;
class QTimer;
class QToolButton;
class StatusPill;
class QCheckBox;
class QResizeEvent;

class TopNavBar : public QWidget {
    Q_OBJECT

public:
    explicit TopNavBar(QWidget* parent = nullptr);

    void setPrimaryItems(const QStringList& labels);
    void setCurrentPrimary(int index);
    int currentPrimary() const;
    void setSessionStatus(bool running, const QString& text);
    void showSaveFeedback();
    void setAutoSaveEnabled(bool enabled);

    void setProfiles(const QStringList& names, const QString& active);
    QString currentProfile() const;
    void setProfileControlsEnabled(bool enabled);
    void showProfileFeedback(const QString& text);
    void setAutoProfileSwitchEnabled(bool enabled);

signals:
    void primaryChanged(int index);
    void saveClicked();
    void autoSaveToggled(bool enabled);
    void autoProfileSwitchToggled(bool enabled);

    void profileSwitchRequested(const QString& name);
    void profileSaveRequested();
    void profileSaveAsRequested();
    void profileRenameRequested();
    void profileDeleteRequested();
    void profileOpenDirRequested();
    void profileRefreshRequested();

protected:
    void resizeEvent(QResizeEvent* event) override;
private:
    QButtonGroup* m_group{};
    QHBoxLayout* m_navRow{};
    StatusPill* m_status{};
    QComboBox* m_profileCombo{};
    QToolButton* m_profileMenuBtn{};
    class QAction* m_autoProfileAction{};
    QString m_profileTip;
    QPushButton* m_saveButton{};
    QCheckBox* m_autoSave{};
    QTimer* m_saveFeedbackTimer{};
    QTimer* m_profileFeedbackTimer{};
};
