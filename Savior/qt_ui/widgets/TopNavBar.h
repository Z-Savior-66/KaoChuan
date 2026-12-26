#pragma once

#include <QStringList>
#include <QWidget>

class QAction;
class QActionGroup;
class QButtonGroup;
class QHBoxLayout;
class QMenu;
class QPushButton;
class QTimer;
class QToolButton;
class StatusPill;
class QCheckBox;
class QPoint;
class QResizeEvent;
class QAbstractButton;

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
    void setWindowMaximized(bool maximized);
    bool isDragRegion(const QPoint& pos) const;

signals:
    void primaryChanged(int index);
    void saveClicked();
    void autoSaveToggled(bool enabled);
    void autoProfileSwitchToggled(bool enabled);
    void minimizeClicked();
    void maximizeClicked();
    void closeClicked();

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
    QPushButton* m_profileBtn{};
    QMenu* m_profileListMenu{};
    QActionGroup* m_profileActionGroup{};
    QToolButton* m_profileMenuBtn{};
    QAction* m_autoProfileAction{};
    QString m_profileTip;
    QPushButton* m_saveButton{};
    QCheckBox* m_autoSave{};
    QTimer* m_saveFeedbackTimer{};
    QTimer* m_profileFeedbackTimer{};
    QAbstractButton* m_minBtn{};
    QAbstractButton* m_maxBtn{};
    QAbstractButton* m_closeBtn{};
};
