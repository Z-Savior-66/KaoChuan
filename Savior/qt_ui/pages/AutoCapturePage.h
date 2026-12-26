#pragma once

#include <QWidget>

class QLabel;
class QLineEdit;
class QSpinBox;
class QDoubleSpinBox;
class QPushButton;
class QSlider;
class ToggleSwitch;
class QComboBox;
class QListWidget;

class AutoCapturePage : public QWidget {
    Q_OBJECT

public:
    explicit AutoCapturePage(QWidget* parent = nullptr);

    void setForceHeld(bool held);
    void setSavedCounts(int session, int total);

private slots:
    void onLoadConfig();
    void saveToConfig();
    void onResetCounter();
    void onOpenDir();

private:
    void refreshConfigHint();
    void refreshClasses();
    void buildSwitchCard();
    void buildThresholdCard();
    void buildForceKeyCard();
    void buildOutputCard();
    void buildStatusCard();

    ToggleSwitch* m_enabled{};
    ToggleSwitch* m_onDetection{};
    ToggleSwitch* m_triggerOnly{};
    ToggleSwitch* m_aimOnly{};
    QComboBox* m_imageFormat{};
    QSpinBox* m_imageQuality{};
    QLabel* m_imageQualityHint{};
    QLabel* m_configHint{};

    QDoubleSpinBox* m_minConf{};
    QDoubleSpinBox* m_maxConf{};
    QLabel*         m_confBandHint{};
    ToggleSwitch*   m_filterDetection{};
    QSpinBox*       m_cooldownMs{};

    QListWidget*    m_forceKeys{};
    QComboBox* m_forceMode{};

    QLineEdit*      m_outputDir{};
    ToggleSwitch*   m_saveLabel{};
    ToggleSwitch* m_profileSubdir{};
    ToggleSwitch* m_dateSubdir{};
    QListWidget* m_excluded{};
    QLabel* m_effectiveDir{};
    QPushButton*    m_openDirBtn{};

    QLabel*         m_forceHeldLabel{};
    QLabel*         m_savedSessionLabel{};
    QLabel*         m_savedTotalLabel{};
    QPushButton*    m_resetBtn{};

    bool m_loading = false;
};
