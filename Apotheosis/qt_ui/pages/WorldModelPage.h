#pragma once
#include <QWidget>
#include <QElapsedTimer>
#include <string>
#include <vector>
#include <array>
class QCheckBox;class QComboBox;class QSpinBox;class QDoubleSpinBox;class QLineEdit;
class QLabel;class QPushButton;class QListWidget;
class WorldSceneView;
class WorldModelPage:public QWidget {
public:
    explicit WorldModelPage(QWidget* parent=nullptr);
private:
    void load();void commit();void poll();void beginCalibration();void sampleCalibration();void syncClasses();
    QCheckBox* enabled_;
    QCheckBox* showScene_;
    QCheckBox* virtualPerson_;
    QCheckBox* distanceAim_;
    QListWidget* distanceClasses_;
    QDoubleSpinBox *distanceThreshold_,*nearY_,*farY_,*nearX_,*farX_;
    QSpinBox* smallHeight_;
    QComboBox *mode_,*bank_,*classes_;
    std::array<QComboBox*,4> partClasses_{};
    QSpinBox *fps_,*width_,*height_,*grace_,*confirm_,*cooldown_;
    QDoubleSpinBox *meters_,*fov_,*margin_,*partRatio_;
    QLineEdit* model_;
    QLabel *status_,*calibrationStatus_,*decision_,*runtimeStatus_;
    QPushButton* calibrate_;
    QWidget* depthControls_;
    WorldSceneView* scene_;
    bool loading_=false,sampling_=false;
    int calibrationBank_=0,calibrationClass_=-1,lastVersion_=-1,totalSamples_=0;
    double calibrationMeters_=0;
    std::string calibrationContext_;
    std::vector<double> heights_;
    std::vector<double> headHeights_,bodyHeights_;
    QElapsedTimer sampleClock_;
};
