#pragma once

#include <QWidget>
#include <functional>
#include <utility>

struct HotkeyProfile;
struct TriggerParams;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QLabel;
class QPushButton;
class QSpinBox;

class TriggerWorkflowEditor final : public QWidget {
public:
    explicit TriggerWorkflowEditor(QWidget* parent = nullptr);
    void load(const HotkeyProfile& profile);
    void save(HotkeyProfile& profile) const;
    void load(const TriggerParams& params);
    void save(TriggerParams& params) const;
    void setChanged(std::function<void()> callback) { changed_ = std::move(callback); }

private:
    void refreshVisibility();
    void changed();
    static QSpinBox* spin(int low, int high, int step, int value, const QString& suffix = {});

    bool loading_ = false;
    bool hasClassRules_ = false;
    bool flashExpanded_ = false;
    std::function<void()> changed_;

    // Core firing
    QCheckBox* enabled_ = nullptr;
    QComboBox* fireMode_ = nullptr;
    QSpinBox* fireDelay_ = nullptr;
    QSpinBox* delayJitter_ = nullptr;
    QSpinBox* fireDuration_ = nullptr;
    QSpinBox* durationJitter_ = nullptr;
    QWidget* durationRow_ = nullptr;
    QSpinBox* fireInterval_ = nullptr;
    QSpinBox* intervalJitter_ = nullptr;
    QWidget* burstPanel_ = nullptr;
    QSpinBox* burstCount_ = nullptr;
    QSpinBox* burstGap_ = nullptr;
    QSpinBox* burstGapJitter_ = nullptr;
    QCheckBox* clickUntilRelease_ = nullptr;
    QSpinBox* lossDelay_ = nullptr;
    QSpinBox* confirmFrames_ = nullptr;

    // Zone & priority
    QComboBox* priorityMode_ = nullptr;
    QSpinBox* minZonePx_ = nullptr;
    QSpinBox* zone_ = nullptr;
    QWidget* zoneRow_ = nullptr;
    QLabel* zoneHint_ = nullptr;

    // Linked actions
    QComboBox* stopMode_ = nullptr;
    QWidget* stopTimedRow_ = nullptr;
    QSpinBox* stopBefore_ = nullptr;
    QSpinBox* stopAfter_ = nullptr;
    QWidget* stopRestoreRow_ = nullptr;
    QSpinBox* stopRestore_ = nullptr;

    QComboBox* scopeMode_ = nullptr;
    QWidget* scopeDelayRow_ = nullptr;
    QSpinBox* scopeDelay_ = nullptr;

    QCheckBox* switchEnabled_ = nullptr;
    QWidget* switchDelayRow_ = nullptr;
    QSpinBox* switchDelay_ = nullptr;

    // Collapsible flash-flick route (collapsed by default)
    QPushButton* flashToggle_ = nullptr;
    QWidget* flashPanel_ = nullptr;
    QComboBox* mode_ = nullptr;
    QLabel* flashHint_ = nullptr;
    QWidget* flashCommonRow_ = nullptr;
    QSpinBox* disappearMs_ = nullptr;
    QWidget* returnSettings_ = nullptr;
    QSpinBox* returnCountsPerSecond_ = nullptr;
    QSpinBox* returnYPercent_ = nullptr;
    QWidget* spinSettings_ = nullptr;
    QSpinBox* spinCountsPerTurn_ = nullptr;
    QSpinBox* turnStepDegrees_ = nullptr;
    QSpinBox* turnDurationMs_ = nullptr;
    QSpinBox* turnHoldMs_ = nullptr;

    // Preserved legacy fields (not cluttering UI, round-tripped safely)
    double legacySnapPxPerCount_ = 1.0;
    int legacySnapMaxCounts_ = 500;
    double legacySnapTolerance_ = 3.0;
    int legacySnapCountsPerSecond_ = 4000;
    int legacySpinCountsPerSecond_ = 5000;
    int legacySpinTurns_ = 1;
    int legacySnapHoldMs_ = 30;
    int legacyCooldownMs_ = 200;
    int legacyReactionDelayMs_ = 0;
    int legacyPrearmExpand_ = 50;
};
