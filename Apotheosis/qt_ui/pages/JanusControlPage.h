#pragma once
#include <QWidget>
#include <optional>
#include <vector>
#include <utility>
#include "janus/janus_proto.h"
#include "hardware/JanusModeHotkey.h"
#include "hardware/JanusRoleSettings.h"

class JanusNetBridge;
class QComboBox;
class QCheckBox;
class QSpinBox;
class QPushButton;
class QLabel;
class QLineEdit;
class QDialog;
class GamepadMappingWidget;

class JanusControlPage : public QWidget {
    Q_OBJECT
public:
    explicit JanusControlPage(QWidget* parent = nullptr);
signals:
    void networkTargetRequested(const QString& ip,int port);
    void secondaryNetworkTargetRequested(const QString& ip,int port);
private:
    JanusRoleSettings m_role;
    QComboBox* m_target{};
    void loadFields();
    void loadGamepad();
    void storeGamepad();
    void populateGamepadModels();
    void updateGamepadDetails();
    QWidget* m_gpFields{};
    QDialog* m_gpDialog{};
    QLabel* m_gpResult{};
    QPushButton *m_gpApply{},*m_gpSave{};
    QComboBox *m_gpBrand{},*m_gpModel{},*m_gpCurve{};
    QSpinBox *m_gpGain{},*m_gpAds{},*m_gpDeadzone{},*m_gpReturn{};
    QSpinBox *m_gpSmooth{},*m_gpLeftLimit{},*m_gpRightLimit{},*m_gpRandomMin{},*m_gpRandomMax{};
    QSpinBox *m_gpSwGain{},*m_gpSwAds{},*m_gpSwDeadzone{},*m_gpSwReturn{},*m_gpSwSmooth{};
    QComboBox* m_gpSwCurve{};
    QCheckBox *m_gpSwInvertX{},*m_gpSwInvertY{};
    QPushButton* m_gpRandom{};
    QWidget* m_gpRandomRange{};
    QLabel* m_gpDetails{};
    GamepadMappingWidget* m_gpMapping{};
    janus::GamepadConfig m_gpConfig=janus::defaultGamepad();
    void refreshStatus();
    void pollModeHotkey();
    void runOperation(int operation,std::optional<bool> role = {}); // 0 read, 1 apply, 2 apply/save, 3 panic
    void updateExplanations();
    void runNetworkOperation(int operation);
    JanusNetBridge* m_bridge{};
    QWidget* m_fields{};
    QComboBox* m_mode{};
    QCheckBox* m_manualMouse{};
    QCheckBox* m_manualKeyboard{};
    QComboBox* m_rate{};
    QCheckBox* m_clone{};
    QCheckBox* m_smooth{};
    QSpinBox* m_steps{};
    QSpinBox* m_maxstep{};
    QSpinBox* m_timeout{};
    QSpinBox* m_kbdHold{};
    QCheckBox* m_autoApply{};
    QLabel* m_connection{};
    QLabel* m_boardState{};
    QLabel* m_modeHint{};
    QLabel* m_connectionBehavior{};
    QLabel* m_result{};
    QPushButton* m_read{};
    QComboBox* m_modeHotkey{};
    std::array<JanusModeHotkey,2> m_modeHotkeyStates;
    bool m_pendingSecondary=false;
    QPushButton* m_apply{};
    QPushButton* m_save{};
    QPushButton* m_panic{};
    QWidget* m_networkFields{};
    QLineEdit* m_networkIp{};
    QLineEdit* m_networkGateway{};
    QLineEdit* m_networkMask{};
    QSpinBox* m_networkPort{};
    QLabel* m_networkCurrent{};
    QLabel* m_networkResult{};
    QPushButton* m_networkRead{};
    QPushButton* m_networkApply{};
    QPushButton* m_networkSave{};
    QPushButton* m_networkUse{};
    std::optional<janus::NetworkConfig> m_networkValue;
};
