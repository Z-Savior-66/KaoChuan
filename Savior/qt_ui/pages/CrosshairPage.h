#pragma once

#include <QWidget>
#include <QList>
#include <functional>
#include <vector>
#include "config/ConfigManager.h"
#include "crosshair/color_lab.h"

class QSlider;
class QCheckBox;
class QSpinBox;
class QDoubleSpinBox;
class QPushButton;
class QComboBox;
class QTimer;
class QVBoxLayout;

class CrosshairPage : public QWidget {
    Q_OBJECT

public:
    enum class Mode { Color, ClassCrosshair, Laser };

    explicit CrosshairPage(QWidget* parent = nullptr, bool laserMode = false);
    explicit CrosshairPage(Mode mode, QWidget* parent = nullptr);
    ~CrosshairPage() override;

signals:
    void refreshHotkeysRequested();
    void openColorCrosshairRequested();

protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

private:
    enum class PickRole { Direct, TargetSample, BackgroundSample };
    void loadConfig();
    void rebuildColorList();
    void saveCrosshairColors();

    void addPreset(int presetIdx);
    void addNewColor();
    void removeColorAt(int index);
    void autoFitCenterCrosshair();
    void pollLiveMaskPreview();

    void toggleColorPick();
    void startColorPick(PickRole role);
    void pollPickedColor();
    void applyPickedColor(int h, int s, int v);
    void updateLabPreview();
    void applyLabProfile();
    void clearLabSamples();
    void finishPicking();

    QSpinBox* m_rectW{};
    QSpinBox* m_rectH{};
    QSpinBox* m_offsetY{};
    QComboBox* m_algorithm{};
    QCheckBox* m_fullRange{};
    QComboBox* m_binding{};
    QWidget* m_parameters{};
    QWidget* m_classCard{};
    QComboBox* m_classCombo{};
    QDoubleSpinBox* m_classOffsetX{};
    QDoubleSpinBox* m_classOffsetY{};
    QDoubleSpinBox* m_classMinConf{};
    QSpinBox* m_classFovW{};
    QSpinBox* m_classFovH{};
    QCheckBox* m_classColorEnhance{};
    QPushButton* m_openColorPageBtn{};
    class QLabel* m_classEnhanceHint{};
    class QLabel* m_colorModeHint{};
    class QLabel* m_emptyBinding{};
    std::function<void(int)> m_updateAlgorithmControls;
    QSpinBox* m_activationDelay{};
    QCheckBox* m_forceNewResult{};
    QCheckBox* m_frequencyEnabled{};
    QDoubleSpinBox* m_frequencyMultiplier{};

    QSpinBox* m_minPixels{};
    QSpinBox* m_closeRadius{};
    Mode m_mode = Mode::Color;
    bool m_laserMode = false;
    QSpinBox* m_laserCenterX{};
    QSpinBox* m_laserCenterY{};
    QSpinBox* m_laserTargetCenterX{};
    QSpinBox* m_laserTargetCenterY{};
    QSpinBox* m_laserTargetRectW{};
    QSpinBox* m_laserTargetRectH{};
    QDoubleSpinBox* m_laserElongation{};
    QDoubleSpinBox* m_laserSmooth{};

    QList<ConfigManager::ColorProfile> m_colors;
    QWidget* m_colorListContainer{};
    QVBoxLayout* m_colorListLayout{};
    QComboBox* m_presetCombo{};
    QPushButton* m_addPresetBtn{};
    QPushButton* m_addColorBtn{};

    QPushButton* m_pickColorBtn{};
    QPushButton* m_autoFitBtn{};
    QTimer* m_pickTimer{};
    QTimer* m_previewTimer{};
    class QLabel* m_liveRoiLabel{};
    class QLabel* m_liveMaskLabel{};
    class QLabel* m_liveMaskStats{};
    bool m_cpuDemandHeld = false;
    int m_pickToken = 0;
    PickRole m_pickRole = PickRole::Direct;
    QPushButton* m_labTargetBtn{};
    QPushButton* m_labBackgroundBtn{};
    QPushButton* m_labApplyBtn{};
    QCheckBox* m_labPreviewToggle{};
    class QLabel* m_labSummary{};
    std::vector<crosshair::ColorLabSample> m_labTargets;
    std::vector<crosshair::ColorLabSample> m_labBackgrounds;
};
