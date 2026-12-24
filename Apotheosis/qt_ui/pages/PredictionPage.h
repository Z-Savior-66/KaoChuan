#pragma once
#include <QWidget>
#include <array>
#include <QElapsedTimer>
#include "control/prediction_reference_sampler.h"
#include "control/prediction_parameters.h"
class QHideEvent;
class QCheckBox;class QComboBox;class QDoubleSpinBox;class QPushButton;class QLabel;
class PredictionPage : public QWidget {
    Q_OBJECT
public: explicit PredictionPage(QWidget* parent=nullptr);
    void setContext(int profile,int bank=-1);
public slots: void reloadFromRuntime();
protected: void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;
private:
    void reloadParameters();void commit();void refreshScope();
    void beginSampling(bool near);void pollSampling();void stopSampling(const QString& message);
    std::string samplingContext()const;
    QComboBox *profile_{},*bank_{},*mode_{},*trigger_{},*editingScopeCombo_{};
    QCheckBox *scopeEnabled_{},*nearEnabled_{};
    QCheckBox *opticAuto_{},*opticListener_{};QComboBox *opticKey_{},*opticResetKey_{};QLabel* opticStatus_{};
    QCheckBox* opticAdsEnabled_{};
    QComboBox *opticAdsKey_{},*opticAdsMode_{};
    QDoubleSpinBox *smoothing_{},*response_{},*reduction_{},*near_{},*far_{};
    std::array<QDoubleSpinBox*,control::activePredictionScopes> x_{},y_{};
    std::array<QLabel*,control::activePredictionScopes> scopeLabels_{};
    QPushButton* useObserved_{};QLabel *validation_{};
    QPushButton *sampleNear_{},*sampleFar_{};
    int editingScope_=0;int scope_=-1;bool loading_=false;bool embedded_=false;
    int referenceEdit_=-1;
    bool sampling_=false,samplingNear_=false;
    int samplingProfile_=-1,samplingBank_=-1,samplingScope_=-1;
    int64_t samplingStartedNs_=0;
    std::string samplingContext_;
    control::PredictionParameters samplingParameters_;
    QElapsedTimer samplingClock_;
    control::PredictionReferenceSampler sampler_;
};
