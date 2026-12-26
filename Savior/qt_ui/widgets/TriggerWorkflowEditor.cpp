#include "widgets/TriggerWorkflowEditor.h"
#include "widgets/IconFont.h"

#include "config/config.h"
#include "mouse/am_trigger.h"
#include "widgets/FormKit.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>

namespace {

QString zh(const char* text) { return QString::fromUtf8(text); }

QLabel* sectionTitle(const QString& text) {
    auto* label = new QLabel(text);
    label->setStyleSheet(
        "color:#D5B56B; font-size:12px; font-weight:700; "
        "padding-top:6px; padding-bottom:2px;");
    return label;
}

QFrame* dividerLine() {
    auto* line = new QFrame;
    line->setFrameShape(QFrame::HLine);
    line->setStyleSheet("background:#2E2C27; max-height:1px; border:none;");
    return line;
}

QWidget* pairedRow(const QString& title, QWidget* primary, const QString& secondaryLabel, QWidget* secondary) {
    auto* row = new QWidget;
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);
    auto* label = new QLabel(title);
    label->setMinimumWidth(145);
    label->setMaximumWidth(175);
    label->setStyleSheet("color:#DCD7CA; font-size:12px;");
    primary->setMaximumWidth(120);
    layout->addWidget(label);
    layout->addWidget(primary);
    if (!secondaryLabel.isEmpty() && secondary) {
        auto* sub = new QLabel(secondaryLabel);
        sub->setStyleSheet("color:#ABA697; font-size:12px;");
        secondary->setMaximumWidth(105);
        layout->addSpacing(6);
        layout->addWidget(sub);
        layout->addWidget(secondary);
    }
    layout->addStretch();
    return row;
}

} // namespace

QSpinBox* TriggerWorkflowEditor::spin(int low, int high, int step, int value, const QString& suffix) {
    auto* box = new QSpinBox;
    box->setRange(low, high);
    box->setSingleStep(step);
    box->setValue(value);
    if (!suffix.isEmpty()) box->setSuffix(suffix);
    return box;
}

TriggerWorkflowEditor::TriggerWorkflowEditor(QWidget* parent) : QWidget(parent) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(8);

    // ── 1. 顶部总开关与开火模式 ──────────────────────────────────────────────
    auto* topRow = new QHBoxLayout;
    topRow->setContentsMargins(0, 0, 0, 0);
    topRow->setSpacing(12);
    enabled_ = new QCheckBox(zh(u8"启用自动扳机"));
    enabled_->setObjectName("triggerEnabled");
    enabled_->setStyleSheet("font-weight:700; color:#F2EBD9;");
    fireMode_ = new QComboBox;
    fireMode_->setObjectName("triggerFireMode");
    fireMode_->addItem(zh(u8"单发点射（狙 / 手枪 / 点射）"), 0);
    fireMode_->addItem(zh(u8"爆发连射（每轮打 N 发）"), 1);
    fireMode_->addItem(zh(u8"区域连射（在区内按住，出区即松）"), 2);
    fireMode_->setMinimumWidth(240);
    topRow->addWidget(enabled_);
    topRow->addSpacing(8);
    topRow->addWidget(new QLabel(zh(u8"开火模式")));
    topRow->addWidget(fireMode_);
    topRow->addStretch();
    root->addLayout(topRow);

    // ── 2. 开火节奏参数 ──────────────────────────────────────────────────────
    root->addWidget(dividerLine());
    root->addWidget(sectionTitle(zh(u8"开火节奏")));

    fireDelay_ = spin(0, 2000, 5, 0, QStringLiteral(" ms"));
    fireDelay_->setObjectName("triggerFireDelay");
    fireDelay_->setToolTip(zh(u8"准星进入命中区后等待多久才开第一枪。0 表示立即开火。"));
    delayJitter_ = spin(0, 500, 2, 0, QStringLiteral(" ms"));
    delayJitter_->setObjectName("triggerDelayJitter");
    delayJitter_->setToolTip(zh(u8"首发延迟的 ± 随机浮动。即使首发延迟为 0，也会在 [0, 浮动] 内随机。"));
    root->addWidget(pairedRow(zh(u8"首发延迟"), fireDelay_, zh(u8"随机 ±"), delayJitter_));

    fireDuration_ = spin(0, 2000, 5, 25, QStringLiteral(" ms"));
    fireDuration_->setObjectName("triggerFireDuration");
    fireDuration_->setToolTip(zh(u8"单发/爆发模式下每发按住左键的时长（0 表示默认 20ms 短点）。"));
    durationJitter_ = spin(0, 500, 2, 0, QStringLiteral(" ms"));
    durationJitter_->setObjectName("triggerDurationJitter");
    durationJitter_->setToolTip(zh(u8"按住时长的 ± 随机浮动。"));
    durationRow_ = pairedRow(zh(u8"按住时长"), fireDuration_, zh(u8"随机 ±"), durationJitter_);
    root->addWidget(durationRow_);

    fireInterval_ = spin(0, 2000, 5, 180, QStringLiteral(" ms"));
    fireInterval_->setObjectName("triggerFireInterval");
    fireInterval_->setToolTip(zh(u8"每发（或每轮爆发/区域连射松开）后的射击冷却间隔。"));
    intervalJitter_ = spin(0, 500, 2, 0, QStringLiteral(" ms"));
    intervalJitter_->setObjectName("triggerIntervalJitter");
    intervalJitter_->setToolTip(zh(u8"射击间隔的 ± 随机浮动。"));
    root->addWidget(pairedRow(zh(u8"射击间隔 / 冷却"), fireInterval_, zh(u8"随机 ±"), intervalJitter_));

    burstPanel_ = new QWidget;
    auto* burstLay = new QVBoxLayout(burstPanel_);
    burstLay->setContentsMargins(0, 0, 0, 0);
    burstLay->setSpacing(6);
    burstCount_ = spin(1, 10, 1, 3, zh(u8" 发"));
    burstCount_->setObjectName("triggerBurstCount");
    burstCount_->setToolTip(zh(u8"爆发连射模式下，单次触发连续打出的子弹数。"));
    burstGap_ = spin(0, 500, 5, 45, QStringLiteral(" ms"));
    burstGap_->setObjectName("triggerClickGap");
    burstGap_->setToolTip(zh(u8"同一轮爆发内，相邻两发之间的短间隔。"));
    burstGapJitter_ = spin(0, 200, 2, 0, QStringLiteral(" ms"));
    burstGapJitter_->setObjectName("triggerClickGapJitter");
    burstLay->addWidget(pairedRow(zh(u8"每轮连发数"), burstCount_, QString(), nullptr));
    burstLay->addWidget(pairedRow(zh(u8"爆发发间间隔"), burstGap_, zh(u8"随机 ±"), burstGapJitter_));
    root->addWidget(burstPanel_);

    lossDelay_ = spin(0, 1000, 5, 20, QStringLiteral(" ms"));
    lossDelay_->setObjectName("triggerLossDelay");
    lossDelay_->setToolTip(zh(u8"准星短暂偏出命中区或模型丢框 1 帧时的防抖宽限；0 表示出区立刻停止。"));
    confirmFrames_ = spin(1, 5, 1, 1, zh(u8" 帧"));
    confirmFrames_->setObjectName("triggerConfirmFrames");
    confirmFrames_->setToolTip(zh(u8"准星连续在命中区内保持多少帧新画面才开火。1 = 即时响应；2~3 可抗模型误检抖动。"));
    root->addWidget(pairedRow(zh(u8"离区防抖宽限"), lossDelay_, zh(u8"连续确认"), confirmFrames_));

    clickUntilRelease_ = new QCheckBox(zh(u8"开第一枪后持续点射直到松开热键（适合无视短暂丢框的连点）"));
    clickUntilRelease_->setObjectName("triggerClickUntilRelease");
    root->addWidget(clickUntilRelease_);

    // ── 3. 命中区与优先级 ────────────────────────────────────────────────────
    root->addWidget(dividerLine());
    root->addWidget(sectionTitle(zh(u8"命中区与目标策略")));

    priorityMode_ = new QComboBox;
    priorityMode_->setObjectName("triggerPriorityMode");
    priorityMode_->addItem(zh(u8"先到先打（准星在哪个允许类别内就打哪个，推荐）"), 0);
    priorityMode_->addItem(zh(u8"严格高优（视野内有高优类别时等高优，不打低优）"), 1);
    priorityMode_->setToolTip(zh(u8"当下方配置了多个扳机类别（如头+身）时生效：先到先打不会因为视野角落有头框就憋着不打身；重叠框仍按列表顺序优先。"));
    root->addWidget(FormKit::fieldRow(zh(u8"多类别优先级"), priorityMode_));

    minZonePx_ = spin(0, 100, 1, 4, QStringLiteral(" px"));
    minZonePx_->setObjectName("triggerMinZonePx");
    minZonePx_->setToolTip(zh(u8"命中区最小宽/高像素下限。远距离目标框很小时防止命中区缩成 1~2px 无法触发；设 0 关闭兜底。"));
    root->addWidget(pairedRow(zh(u8"最小命中区兜底"), minZonePx_, QString(), nullptr));

    zone_ = spin(10, 1000, 5, 100, QStringLiteral(" %"));
    zone_->setObjectName("triggerZonePercent");
    zone_->setToolTip(zh(u8"未在下方添加逐类别规则时使用的默认命中区比例（相对目标框宽/高）。"));
    zoneRow_ = pairedRow(zh(u8"默认命中区比例"), zone_, QString(), nullptr);
    root->addWidget(zoneRow_);
    zoneHint_ = new QLabel(zh(u8"当前已启用下方逐类别命中区规则，默认比例自动让位于逐类别设置。"));
    zoneHint_->setStyleSheet("color:#8E897C; font-size:11px;");
    zoneHint_->setWordWrap(true);
    root->addWidget(zoneHint_);

    // ── 4. 联动动作（自动急停 / 自动开镜 / 3-1 切枪）──────────────────────────
    root->addWidget(dividerLine());
    root->addWidget(sectionTitle(zh(u8"联动动作")));

    stopMode_ = new QComboBox;
    stopMode_->setObjectName("triggerAutoStop");
    stopMode_->addItem(zh(u8"关闭"), 0);
    stopMode_->addItem(zh(u8"定时屏蔽移动键（开火前/后急停）"), 1);
    stopMode_->addItem(zh(u8"在区内持续屏蔽移动键"), 2);
    stopMode_->addItem(zh(u8"无缝急停（硬件反向急停）"), 3);
    root->addWidget(FormKit::fieldRow(zh(u8"自动急停"), stopMode_));

    stopBefore_ = spin(0, 1000, 5, 0, QStringLiteral(" ms"));
    stopBefore_->setObjectName("triggerStopBefore");
    stopAfter_ = spin(0, 1000, 5, 60, QStringLiteral(" ms"));
    stopAfter_->setObjectName("triggerStopAfter");
    stopTimedRow_ = pairedRow(zh(u8"急停前置"), stopBefore_, zh(u8"开火后保持"), stopAfter_);
    root->addWidget(stopTimedRow_);

    stopRestore_ = spin(0, 2000, 5, 60, QStringLiteral(" ms"));
    stopRestore_->setObjectName("triggerStopRestore");
    stopRestoreRow_ = pairedRow(zh(u8"无缝急停恢复"), stopRestore_, QString(), nullptr);
    root->addWidget(stopRestoreRow_);

    scopeMode_ = new QComboBox;
    scopeMode_->setObjectName("triggerAutoScope");
    scopeMode_->addItem(zh(u8"关闭"), 0);
    scopeMode_->addItem(zh(u8"点按右键开镜"), 1);
    scopeMode_->addItem(zh(u8"长按右键开镜"), 2);
    scopeMode_->addItem(zh(u8"智能长按开镜"), 4);
    root->addWidget(FormKit::fieldRow(zh(u8"自动开镜"), scopeMode_));

    scopeDelay_ = spin(0, 2000, 10, 0, QStringLiteral(" ms"));
    scopeDelay_->setObjectName("triggerScopeDelay");
    scopeDelay_->setToolTip(zh(u8"按下右键后等待开镜动画稳定的时长，结束后才开火。"));
    scopeDelayRow_ = pairedRow(zh(u8"开镜稳定等待"), scopeDelay_, QString(), nullptr);
    root->addWidget(scopeDelayRow_);

    switchEnabled_ = new QCheckBox(zh(u8"开火后自动 3-1 切枪（狙击取消后摇）"));
    switchEnabled_->setObjectName("triggerSwitch31");
    root->addWidget(switchEnabled_);
    switchDelay_ = spin(0, 2000, 5, 50, QStringLiteral(" ms"));
    switchDelay_->setObjectName("triggerSwitch31Delay");
    switchDelayRow_ = pairedRow(zh(u8"开火后切枪延迟"), switchDelay_, QString(), nullptr);
    root->addWidget(switchDelayRow_);

    // ── 5. 闪打高级路线（默认折叠）───────────────────────────────────────────
    root->addWidget(dividerLine());
    flashToggle_ = new QPushButton;
    flashToggle_->setObjectName("triggerFlashToggle");
    flashToggle_->setCursor(Qt::PointingHandCursor);
    flashToggle_->setIconSize(QSize(14, 14));
    flashToggle_->setStyleSheet(
        "QPushButton { text-align:left; padding:6px 10px; border:1px solid #3C382F; "
        "border-radius:6px; background:#1A1A1D; color:#D5B56B; font-size:12px; font-weight:600; }"
        "QPushButton:hover { border-color:#8E7950; background:#23211C; }");
    root->addWidget(flashToggle_);

    flashPanel_ = new QWidget;
    flashPanel_->setVisible(false);
    auto* flashLay = new QVBoxLayout(flashPanel_);
    flashLay->setContentsMargins(10, 6, 6, 4);
    flashLay->setSpacing(6);

    mode_ = new QComboBox;
    mode_->setObjectName("triggerRouteMode");
    mode_->addItem(zh(u8"常规扳机（不回位、不旋转）"), 0);
    mode_->addItem(zh(u8"正身闪打（目标消失后反向回位）"), 1);
    mode_->addItem(zh(u8"背身闪打（分段 360° 旋转搜索）"), 2);
    flashLay->addWidget(FormKit::fieldRow(zh(u8"击杀后路线"), mode_));

    flashHint_ = new QLabel;
    flashHint_->setWordWrap(true);
    flashHint_->setStyleSheet("color:#ABA697; font-size:11px;");
    flashLay->addWidget(flashHint_);

    disappearMs_ = spin(0, 2000, 10, 80, QStringLiteral(" ms"));
    disappearMs_->setObjectName("triggerFlashDisappearMs");
    flashCommonRow_ = pairedRow(zh(u8"目标消失确认"), disappearMs_, QString(), nullptr);
    flashLay->addWidget(flashCommonRow_);

    returnSettings_ = new QWidget;
    auto* retLay = new QVBoxLayout(returnSettings_);
    retLay->setContentsMargins(0, 0, 0, 0);
    retLay->setSpacing(6);
    returnCountsPerSecond_ = spin(12000, 40000, 1000, 16000, zh(u8" 计数/秒"));
    returnCountsPerSecond_->setObjectName("triggerReturnSpeed");
    returnYPercent_ = spin(0, 150, 5, 75, QStringLiteral(" %"));
    returnYPercent_->setObjectName("triggerReturnYPercent");
    retLay->addWidget(pairedRow(zh(u8"回位速度"), returnCountsPerSecond_, zh(u8"Y 回拉比例"), returnYPercent_));
    flashLay->addWidget(returnSettings_);

    spinSettings_ = new QWidget;
    auto* spinLay = new QVBoxLayout(spinSettings_);
    spinLay->setContentsMargins(0, 0, 0, 0);
    spinLay->setSpacing(6);
    spinCountsPerTurn_ = spin(100, 200000, 500, 2400);
    spinCountsPerTurn_->setObjectName("triggerSpinCountsPerTurn");
    turnStepDegrees_ = spin(1, 180, 5, 90, QStringLiteral(" °"));
    turnStepDegrees_->setObjectName("triggerTurnStepDegrees");
    turnDurationMs_ = spin(10, 1000, 5, 40, QStringLiteral(" ms"));
    turnDurationMs_->setObjectName("triggerTurnDurationMs");
    turnHoldMs_ = spin(0, 10000, 50, 300, QStringLiteral(" ms"));
    turnHoldMs_->setObjectName("triggerTurnHoldMs");
    spinLay->addWidget(pairedRow(zh(u8"360° 对应计数"), spinCountsPerTurn_, zh(u8"每段转角"), turnStepDegrees_));
    spinLay->addWidget(pairedRow(zh(u8"每段转动耗时"), turnDurationMs_, zh(u8"停留识别"), turnHoldMs_));
    flashLay->addWidget(spinSettings_);

    root->addWidget(flashPanel_);

    // ── Signals ──────────────────────────────────────────────────────────────
    connect(flashToggle_, &QPushButton::clicked, this, [this] {
        flashExpanded_ = !flashExpanded_;
        refreshVisibility();
    });

    auto wire = [this] { changed(); };
    for (auto* box : {enabled_, clickUntilRelease_, switchEnabled_})
        connect(box, &QCheckBox::toggled, this, wire);
    for (auto* combo : {fireMode_, priorityMode_, stopMode_, scopeMode_, mode_})
        connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, wire);
    for (auto* s : {fireDelay_, delayJitter_, fireDuration_, durationJitter_,
                    fireInterval_, intervalJitter_, burstCount_, burstGap_, burstGapJitter_,
                    lossDelay_, confirmFrames_, minZonePx_, zone_,
                    stopBefore_, stopAfter_, stopRestore_, scopeDelay_, switchDelay_,
                    disappearMs_, returnCountsPerSecond_, returnYPercent_,
                    spinCountsPerTurn_, turnStepDegrees_, turnDurationMs_, turnHoldMs_})
        connect(s, QOverload<int>::of(&QSpinBox::valueChanged), this, wire);

    refreshVisibility();
}

void TriggerWorkflowEditor::changed() {
    if (loading_) return;
    refreshVisibility();
    if (changed_) changed_();
}

void TriggerWorkflowEditor::refreshVisibility() {
    const int fm = fireMode_->currentData().toInt();
    const bool isTap = fm == 0;
    const bool isBurst = fm == 1;
    const bool isHold = fm >= 2;
    const bool sw31 = switchEnabled_->isChecked();
    const int branch = mode_->currentData().toInt();

    durationRow_->setVisible(!isHold || sw31);
    burstPanel_->setVisible(isBurst && !sw31);
    clickUntilRelease_->setVisible((isTap || isBurst) && !sw31 && branch == 0);

    zoneRow_->setEnabled(!hasClassRules_);
    zoneHint_->setVisible(hasClassRules_);

    const int stopM = stopMode_->currentData().toInt();
    stopTimedRow_->setVisible(stopM == 1);
    stopRestoreRow_->setVisible(stopM == 3);

    scopeDelayRow_->setVisible(scopeMode_->currentData().toInt() != 0);
    switchDelayRow_->setVisible(sw31);

    flashToggle_->setIcon(IconFont::icon(
        flashExpanded_ ? QStringLiteral("chevron-down") : QStringLiteral("chevron-right"),
        14, QStringLiteral("#D5B56B")));
    const QString routeTag = branch == 1 ? zh(u8"已启用：正身闪打回位")
                           : branch == 2 ? zh(u8"已启用：背身旋转搜索")
                                         : zh(u8"当前：常规扳机");
    flashToggle_->setText(zh(u8"高级路线 · 闪打（") + routeTag + zh(u8"）"));
    flashPanel_->setVisible(flashExpanded_);
    flashCommonRow_->setVisible(branch != 0);
    returnSettings_->setVisible(branch == 1);
    spinSettings_->setVisible(branch == 2);
    flashHint_->setVisible(branch != 0);
    if (branch == 1) {
        flashHint_->setText(zh(u8"正身闪打：先按上方扳机开火；目标消失后按确认位移 X 反向回位、Y 按比例回拉，再处理下一目标。"));
    } else if (branch == 2) {
        flashHint_->setText(zh(u8"背身闪打：每段转完停留识别并按上方扳机开火，无目标后转下一段，一次按住热键累计最多 360°。"));
    }
}

void TriggerWorkflowEditor::load(const HotkeyProfile& p) {
    load(triggerParamsOf(p));
    hasClassRules_ = !p.trigger_classes.empty();
    refreshVisibility();
}

void TriggerWorkflowEditor::save(HotkeyProfile& p) const {
    TriggerParams params;
    save(params);
    applyTriggerParams(p, params);
}

void TriggerWorkflowEditor::load(const TriggerParams& p) {
    loading_ = true;
    hasClassRules_ = false;
    enabled_->setChecked(p.trigger_enabled);

    const int normalizedFm = static_cast<int>(boss::amFireMode(p.trigger_fire_mode, p.trigger_fire_duration));
    fireMode_->setCurrentIndex(std::max(0, fireMode_->findData(normalizedFm)));

    fireDelay_->setValue(p.trigger_fire_delay);
    delayJitter_->setValue(p.trigger_delay_jitter_ms);
    fireDuration_->setValue(p.trigger_fire_duration);
    durationJitter_->setValue(p.trigger_duration_jitter_ms);
    fireInterval_->setValue(p.trigger_fire_interval);
    intervalJitter_->setValue(p.trigger_interval_jitter_ms);
    burstCount_->setValue(std::clamp(p.trigger_burst_count, 1, 10));
    burstGap_->setValue(p.trigger_click_gap_ms >= 0 ? p.trigger_click_gap_ms : 45);
    burstGapJitter_->setValue(p.trigger_click_gap_jitter_ms >= 0 ? p.trigger_click_gap_jitter_ms : 0);
    clickUntilRelease_->setChecked(p.trigger_click_until_release);
    lossDelay_->setValue(std::clamp(p.trigger_loss_delay_ms, 0, 1000));
    confirmFrames_->setValue(std::clamp(p.trigger_confirm_frames, 1, 5));

    priorityMode_->setCurrentIndex(std::max(0, priorityMode_->findData(std::clamp(p.trigger_priority_mode, 0, 1))));
    minZonePx_->setValue(std::clamp(p.trigger_min_zone_px, 0, 100));
    zone_->setValue(std::clamp(p.trigger_y_percent, 10, 1000));

    stopMode_->setCurrentIndex(std::max(0, stopMode_->findData(p.trigger_auto_stop)));
    stopBefore_->setValue(p.trigger_stop_before_ms);
    stopAfter_->setValue(p.trigger_stop_after_ms);
    stopRestore_->setValue(p.trigger_stop_restore_ms);

    scopeMode_->setCurrentIndex(std::max(0, scopeMode_->findData(p.trigger_auto_scope)));
    scopeDelay_->setValue(p.trigger_scope_delay_ms);

    switchEnabled_->setChecked(p.trigger_weapon_switch31);
    switchDelay_->setValue(p.trigger_switch31_delay_ms);

    mode_->setCurrentIndex(std::max(0, mode_->findData(std::clamp(p.trigger_mode, 0, 2))));
    disappearMs_->setValue(p.trigger_flash_disappear_ms);
    returnCountsPerSecond_->setValue(p.trigger_return_counts_per_second);
    returnYPercent_->setValue(p.trigger_return_y_percent);
    spinCountsPerTurn_->setValue(p.trigger_spin_counts_per_turn);
    turnStepDegrees_->setValue(p.trigger_spin_step_degrees);
    turnDurationMs_->setValue(p.trigger_spin_step_ms);
    turnHoldMs_->setValue(p.trigger_spin_hold_ms);

    // Keep legacy fields intact on save
    legacySnapPxPerCount_ = p.trigger_snap_px_per_count;
    legacySnapMaxCounts_ = p.trigger_snap_max_counts;
    legacySnapTolerance_ = p.trigger_snap_tolerance_px;
    legacySnapCountsPerSecond_ = p.trigger_snap_counts_per_second;
    legacySpinCountsPerSecond_ = p.trigger_spin_counts_per_second;
    legacySpinTurns_ = p.trigger_spin_turns;
    legacySnapHoldMs_ = p.trigger_snap_fire_hold_ms;
    legacyCooldownMs_ = p.trigger_snap_cooldown_ms;
    legacyReactionDelayMs_ = p.trigger_reaction_delay_ms;
    legacyPrearmExpand_ = p.trigger_prearm_expand_percent;

    loading_ = false;
    refreshVisibility();
}

void TriggerWorkflowEditor::save(TriggerParams& p) const {
    p.trigger_enabled = enabled_->isChecked();
    p.trigger_fire_mode = fireMode_->currentData().toInt();
    p.trigger_mode = mode_->currentData().toInt();

    p.trigger_fire_delay = fireDelay_->value();
    p.trigger_delay_jitter_ms = delayJitter_->value();
    p.trigger_fire_duration = fireDuration_->value();
    p.trigger_duration_jitter_ms = durationJitter_->value();
    p.trigger_fire_interval = fireInterval_->value();
    p.trigger_interval_jitter_ms = intervalJitter_->value();
    p.trigger_burst_count = burstCount_->value();
    p.trigger_click_gap_ms = burstGap_->value();
    p.trigger_click_gap_jitter_ms = burstGapJitter_->value();
    p.trigger_click_until_release = clickUntilRelease_->isChecked();
    p.trigger_loss_delay_ms = lossDelay_->value();
    p.trigger_confirm_frames = confirmFrames_->value();

    p.trigger_priority_mode = priorityMode_->currentData().toInt();
    p.trigger_min_zone_px = minZonePx_->value();
    p.trigger_y_percent = zone_->value();

    p.trigger_auto_stop = stopMode_->currentData().toInt();
    p.trigger_stop_before_ms = stopBefore_->value();
    p.trigger_stop_after_ms = stopAfter_->value();
    p.trigger_stop_restore_ms = stopRestore_->value();

    p.trigger_auto_scope = scopeMode_->currentData().toInt();
    p.trigger_scope_delay_ms = scopeDelay_->value();

    p.trigger_weapon_switch31 = switchEnabled_->isChecked();
    p.trigger_switch31_delay_ms = switchDelay_->value();

    p.trigger_flash_disappear_ms = disappearMs_->value();
    p.trigger_return_counts_per_second = returnCountsPerSecond_->value();
    p.trigger_return_y_percent = returnYPercent_->value();
    p.trigger_spin_counts_per_turn = spinCountsPerTurn_->value();
    p.trigger_spin_step_degrees = turnStepDegrees_->value();
    p.trigger_spin_step_ms = turnDurationMs_->value();
    p.trigger_spin_hold_ms = turnHoldMs_->value();

    p.trigger_snap_px_per_count = legacySnapPxPerCount_;
    p.trigger_snap_max_counts = legacySnapMaxCounts_;
    p.trigger_snap_tolerance_px = legacySnapTolerance_;
    p.trigger_snap_counts_per_second = legacySnapCountsPerSecond_;
    p.trigger_spin_counts_per_second = legacySpinCountsPerSecond_;
    p.trigger_spin_turns = legacySpinTurns_;
    p.trigger_snap_fire_hold_ms = legacySnapHoldMs_;
    p.trigger_snap_cooldown_ms = legacyCooldownMs_;
    p.trigger_reaction_delay_ms = legacyReactionDelayMs_;
    p.trigger_prearm_enabled = false;
    p.trigger_prearm_expand_percent = legacyPrearmExpand_;
    p.trigger_switch_cooldown_ms = 0;
}
