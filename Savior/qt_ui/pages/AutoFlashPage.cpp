#include "pages/AutoFlashPage.h"

#include "config/config.h"
#include "config/ConfigManager.h"
#include "config/config_bridge.h"
#include "macro/macro_config.h"
#include "runtime/aim_telemetry.h"
#include "runtime/auto_flash_rules.h"
#include "widgets/CardWidget.h"
#include "widgets/FormKit.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <chrono>
#include <mutex>
#include <set>

extern Config config;
extern std::recursive_mutex configMutex;

namespace {

// 行控件里存的是真实类别 id；这里给出“可用类别”列表（模型类别 + 已保存规则里
// 用到的类别 + 各热键瞄点/扳机引用过的类别），保证没加载模型时也能编辑。
std::vector<std::pair<int, QString>> availableFlashClasses()
{
    std::vector<std::pair<int, QString>> out;
    auto push = [&out](int id, const QString& name) {
        if (id < 0) return;
        for (const auto& entry : out) if (entry.first == id) return;
        out.emplace_back(id, name);
    };
    std::lock_guard<std::recursive_mutex> lock(configMutex);
    for (const auto& cf : config.class_filters)
        push(cf.class_id, QString::fromStdString(cf.class_name));
    for (const auto& rule : config.auto_flash_rules)
        if (rule.class_id >= 0) push(rule.class_id, QStringLiteral("已保存类别"));
    for(const auto& rule:config.auto_flash_distance_rules)
        if(rule.class_id>=0)push(rule.class_id,QStringLiteral("距离规则类别"));
    for (const auto& hk : config.hotkeys) {
        for (const auto& c : hk.aim_classes) push(c.class_id, QStringLiteral("瞄准类别"));
        for (const auto& c : hk.trigger_classes) push(c.class_id, QStringLiteral("扳机类别"));
    }
    std::sort(out.begin(), out.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    return out;
}

} // namespace

AutoFlashPage::AutoFlashPage(QWidget* parent) : QWidget(parent) {
    auto* outer = new QVBoxLayout(this);
    outer->setContentsMargins(0, 0, 0, 0);
    auto* scroll = new QScrollArea;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    outer->addWidget(scroll);
    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(14);
    scroll->setWidget(content);

    auto* card = new CardWidget(QStringLiteral("自动爆闪"), QStringLiteral("keyboard"));
    enabled_ = new QCheckBox(QStringLiteral("启用自动爆闪（总开关）"));
    card->contentLayout()->addWidget(enabled_);
    const QString hint = QStringLiteral(
        "每个热键在瞄准设置中都有“此热键允许自动爆闪”独立开关，同时打开本页总开关才生效。"
        "按住瞄准热键且已锁定目标时，独立检查范围内所有部位，任意一个检测框面积达标就点按一次，不受自瞄部位优先级影响。"
        "添加类别后，仅检查所列类别，各自使用阈值与确认时间。"
        "输出可以选键盘键、鼠标键，也可以选“滚轮 · 上/下”——滚轮是滚一格，"
        "没有按下/松开两个阶段，不会卡在按住状态。"
        "有部位持续达标时不会连续按；所有部位都低于阈值后再次达标，可重新触发。"
        "滚轮读取只能靠本机钩子（被控端盒子不上报物理滚轮），所以本机滚轮热键仅在 WINDOWS 输入方式下有效；硬件模式不读取推理机本地鼠标。");
    card->setToolTip(hint);
    enabled_->setToolTip(hint);
    mode_=new QComboBox;mode_->setObjectName("autoFlashMode");
    mode_->addItems({QStringLiteral("检测框面积（%）"),QStringLiteral("世界模型距离（米）")});
    card->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("判断模式"),mode_));
    auto* modeNote=new QLabel(QStringLiteral("距离模式：目标估算距离 ≤ 设置米数时触发。需启用世界模型、完成靶场标定及类别对应；距离未知或过期时不触发。两种模式分别保存全局值与类别规则。"));
    modeNote->setWordWrap(true);card->contentLayout()->addWidget(modeNote);

    area_ = new QDoubleSpinBox;
    area_->setRange(0.1, 100.0);
    area_->setDecimals(1);
    area_->setSingleStep(0.5);
    area_->setSuffix(QStringLiteral(" %"));
    area_->setObjectName("autoFlashArea");
    area_->setToolTip(QStringLiteral("类别列表为空时使用此阈值。"));
    card->contentLayout()->addWidget(FormKit::fieldRow(
        QStringLiteral("触发设定（% / m）"), area_));
    confirmationMs_ = new QSpinBox;
    confirmationMs_->setObjectName("autoFlashConfirmationMs");
    confirmationMs_->setRange(0, 5000);
    confirmationMs_->setSingleStep(10);
    confirmationMs_->setSuffix(QStringLiteral(" ms"));
    confirmationMs_->setToolTip(QStringLiteral("要求检测连续达标的时间。0 表示达标即触发。"));
    card->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("触发确认时间"), confirmationMs_));

    {
        auto* ruleCard = new CardWidget(QStringLiteral("类别触发规则"), QStringLiteral("target"));
        const QString ruleHint = QStringLiteral("每个类别独立设置阈值和确认时间。任一所列类别连续达标即可触发。");
        ruleCard->setToolTip(ruleHint);
        auto* ruleContainer = new QWidget;
        ruleLayout_ = new QVBoxLayout(ruleContainer);
        ruleLayout_->setContentsMargins(0, 0, 0, 0);
        ruleLayout_->setSpacing(6);
        ruleCard->contentLayout()->addWidget(ruleContainer);
        auto* addRule = new QPushButton(QStringLiteral("+ 添加类别阈值"));
        addRule->setObjectName("autoFlashRuleAdd");
        addRule->setCursor(Qt::PointingHandCursor);
        ruleCard->contentLayout()->addWidget(addRule);
        ruleSummary_ = new QLabel;
        ruleSummary_->setWordWrap(true);
        ruleSummary_->setStyleSheet(QStringLiteral("color:#ABA697;font-size:12px;"));
        ruleCard->contentLayout()->addWidget(ruleSummary_);
        connect(addRule, &QPushButton::clicked, this, [this] {
            std::set<int> used;
            for (auto* row : ruleRows_)
                if (auto* combo = row->findChild<QComboBox*>("autoFlashRuleClass"))
                    used.insert(combo->currentData().toInt());
            int pick = -1;
            for (const auto& entry : availableFlashClasses())
                if (!used.count(entry.first)) { pick = entry.first; break; }
            if (pick < 0) {
                ruleSummary_->setText(QStringLiteral("没有其它可选类别了：请在 AI 模型页确认类别列表，"
                    "或先删除一行。"));
                return;
            }
            addRuleRow(pick, area_->value(), confirmationMs_->value());
            commitRules();
        });
        layout->addWidget(ruleCard);
    }

    key_ = new QComboBox;
    key_->addItem(QStringLiteral("请选择输出按键"), QString());
    const struct { const char* id; const char* label; } mouseKeys[] = {
        {"LeftMouseButton", "鼠标左键"}, {"RightMouseButton", "鼠标右键"},
        {"MiddleMouseButton", "鼠标中键"}, {"X1MouseButton", "鼠标侧键 4"},
        {"X2MouseButton", "鼠标侧键 5"}};
    for (const auto& mouse : mouseKeys)
        key_->addItem(QString::fromUtf8(mouse.label), QString::fromUtf8(mouse.id));
    // 滚轮爆闪：输出一次滚动（上/下各一格），没有“按下/松开”两阶段，
    // 因此不会出现只按下没松开而卡住的情况。
    for (const auto& wheel : macros::wheelKeys())
        key_->addItem(QString::fromUtf8(wheel.label), QString::fromLatin1(wheel.id));
    for (const auto& keyboard : macros::keys())
        key_->addItem(QString::fromStdString(keyboard.label),
                      QString::fromStdString(keyboard.id));
    card->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("点按按键"), key_));
    pressMs_ = new QSpinBox;
    pressMs_->setObjectName("autoFlashPressMs");
    pressMs_->setRange(1, 10000); pressMs_->setSingleStep(5); pressMs_->setSuffix(QStringLiteral(" ms"));
    pressMs_->setToolTip(QStringLiteral("键盘键或鼠标键成功按下后保持的时长。滚轮仍只滚一格，不使用按下时长。松开瞄准热键、关闭功能或切换方案会提前释放。"));
    card->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("触发按键按下时长"), pressMs_));
    cooldownMs_ = new QSpinBox;
    cooldownMs_->setObjectName("autoFlashCooldownMs");
    cooldownMs_->setRange(0, 60000); cooldownMs_->setSingleStep(10); cooldownMs_->setSuffix(QStringLiteral(" ms"));
    cooldownMs_->setToolTip(QStringLiteral("两次触发之间的最短间隔，从上次触发开始计时。持续达标只触发一次，需先退出阈值再进入；0 表示不额外限制触发间隔。"));
    card->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("爆闪冷却"), cooldownMs_));

    currentArea_ = new QLabel;
    currentArea_->setStyleSheet(QStringLiteral("color:#D5B56B;font-size:13px;font-weight:600;"));
    card->contentLayout()->addWidget(currentArea_);
    layout->insertWidget(0,card);
    layout->addStretch();

    connect(enabled_, &QCheckBox::toggled, this, [this] { commit(); });
    connect(mode_,&QComboBox::currentIndexChanged,this,[this](int index){
        {std::lock_guard<std::recursive_mutex> lock(configMutex);config.auto_flash_mode=index;}
        refresh();ConfigBridge::instance().markDirty();
    });
    connect(area_, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [this] { commit(); });
    connect(key_, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this] {
                pressMs_->setEnabled(macros::wheelNotches(key_->currentData().toString().toStdString()) == 0);
                commit();
            });
    for (auto* input : {pressMs_, cooldownMs_, confirmationMs_})
        connect(input, QOverload<int>::of(&QSpinBox::valueChanged), this, [this] { commit(); });
    connect(&ConfigManager::instance(), &ConfigManager::configLoaded,
            this, [this] { refresh(); });
    auto* timer = new QTimer(this);
    timer->setInterval(100);
    connect(timer, &QTimer::timeout, this, [this] { refreshArea(); });
    timer->start();
    refresh();
    refreshArea();
}

QWidget* AutoFlashPage::addRuleRow(int classId, double areaPercent, int confirmationMs)
{
    auto* row = new QWidget;
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);

    auto* combo = new QComboBox;
    combo->setObjectName("autoFlashRuleClass");
    for (const auto& entry : availableFlashClasses())
        combo->addItem(QStringLiteral("[%1] %2").arg(entry.first).arg(entry.second), entry.first);
    if (combo->findData(classId) < 0)
        combo->addItem(QStringLiteral("类别 %1").arg(classId), classId);
    combo->setCurrentIndex(combo->findData(classId));
    layout->addWidget(combo, 1);

    auto* spin = new QDoubleSpinBox;
    spin->setObjectName("autoFlashRuleArea");
    spin->setRange(0.1, editingMode_==1?10000.0:100.0);
    spin->setDecimals(1);
    spin->setSingleStep(0.5);
    spin->setSuffix(editingMode_==1?QStringLiteral(" m"):QStringLiteral(" %"));
    spin->setValue(areaPercent);
    layout->addWidget(spin);
    auto* confirm = new QSpinBox;
    confirm->setObjectName("autoFlashRuleConfirmationMs");
    confirm->setRange(0, 5000);
    confirm->setSingleStep(10);
    confirm->setSuffix(QStringLiteral(" ms"));
    confirm->setAccessibleName(QStringLiteral("类别触发确认时间"));
    confirm->setToolTip(QStringLiteral("本类别连续达标的时间"));
    confirm->setValue(confirmationMs);
    layout->addWidget(confirm);

    auto* remove = new QPushButton(QStringLiteral("删除"));
    remove->setObjectName("autoFlashRuleRemove");
    remove->setCursor(Qt::PointingHandCursor);
    layout->addWidget(remove);

    ruleLayout_->addWidget(row);
    ruleRows_.push_back(row);

    connect(combo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { commitRules(); });
    connect(spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            this, [this](double) { commitRules(); });
    connect(remove, &QPushButton::clicked, this, [this, row] {
        ruleRows_.erase(std::remove(ruleRows_.begin(), ruleRows_.end(), row), ruleRows_.end());
        ruleLayout_->removeWidget(row);
        row->deleteLater();
        commitRules();
    });
    connect(confirm, &QSpinBox::valueChanged, this, [this] { commitRules(); });
    return row;
}

void AutoFlashPage::rebuildRuleRows()
{
    for (auto* row : ruleRows_) {
        ruleLayout_->removeWidget(row);
        row->deleteLater();
    }
    ruleRows_.clear();
    std::vector<runtime::AutoFlashRule> rules;
    {
        std::lock_guard<std::recursive_mutex> lock(configMutex);
        rules = editingMode_==1?config.auto_flash_distance_rules:config.auto_flash_rules;
    }
    for (const auto& rule : rules) {
        if (rule.class_id < 0) continue; // 兜底行由上面的全局阈值承担
        addRuleRow(rule.class_id, rule.area_percent, rule.confirmation_ms);
    }
}

void AutoFlashPage::commitRules()
{
    std::vector<runtime::AutoFlashRule> rules;
    for (auto* row : ruleRows_) {
        auto* combo = row->findChild<QComboBox*>("autoFlashRuleClass");
        auto* spin = row->findChild<QDoubleSpinBox*>("autoFlashRuleArea");
        auto* confirm = row->findChild<QSpinBox*>("autoFlashRuleConfirmationMs");
        if (!combo || !spin || !confirm) continue;
        const int classId = combo->currentData().toInt();
        if (std::any_of(rules.begin(), rules.end(),
                        [&](const runtime::AutoFlashRule& r) { return r.class_id == classId; }))
            continue; // 同一类别只留第一行
        rules.push_back({classId, spin->value(), confirm->value()});
    }
    {
        std::lock_guard<std::recursive_mutex> lock(configMutex);
        if(editingMode_==1)config.auto_flash_distance_rules=rules;else config.auto_flash_rules = rules;
    }
    ConfigBridge::instance().markDirty();
    updateRuleControls();
}

void AutoFlashPage::updateRuleControls() {
    const bool useGlobal = ruleRows_.empty();
    area_->setEnabled(useGlobal);
    confirmationMs_->setEnabled(useGlobal);
    ruleSummary_->setText(useGlobal
        ? QStringLiteral("使用上方的全局触发设定和确认时间。")
        : QStringLiteral("只检查已添加的类别。每行依次设置类别、触发阈值和确认时间。"));
}

void AutoFlashPage::refresh() {
    bool enabled;
    int pressMs, cooldownMs, confirmationMs;
    double area;
    QString key;
    {
        std::lock_guard<std::recursive_mutex> lock(configMutex);
        enabled = config.auto_flash_enabled;
        editingMode_=config.auto_flash_mode;
        area = editingMode_==1?config.auto_flash_distance_meters:config.auto_flash_area_percent;
        key = QString::fromStdString(config.auto_flash_key);
        pressMs = config.auto_flash_press_ms;
        cooldownMs = config.auto_flash_cooldown_ms;
        confirmationMs = config.auto_flash_confirmation_ms;
    }
    const QSignalBlocker b1(enabled_), b2(area_), b3(key_),b4(mode_), b5(pressMs_), b6(cooldownMs_), b7(confirmationMs_);
    mode_->setCurrentIndex(editingMode_);area_->setRange(.1,editingMode_==1?10000.:100.);
    area_->setSuffix(editingMode_==1?QStringLiteral(" m"):QStringLiteral(" %"));
    enabled_->setChecked(enabled);
    area_->setValue(area);
    const int index = key_->findData(key);
    key_->setCurrentIndex(index >= 0 ? index : 0);
    pressMs_->setValue(pressMs); cooldownMs_->setValue(cooldownMs);
    confirmationMs_->setValue(confirmationMs);
    pressMs_->setEnabled(macros::wheelNotches(key_->currentData().toString().toStdString()) == 0);
    rebuildRuleRows();
    updateRuleControls();
}

void AutoFlashPage::commit() {
    {
        std::lock_guard<std::recursive_mutex> lock(configMutex);
        config.auto_flash_enabled = enabled_->isChecked();
        if(editingMode_==1)config.auto_flash_distance_meters=area_->value();else config.auto_flash_area_percent = area_->value();
        config.auto_flash_key = key_->currentData().toString().toStdString();
        config.auto_flash_press_ms = pressMs_->value();
        config.auto_flash_cooldown_ms = cooldownMs_->value();
        config.auto_flash_confirmation_ms = confirmationMs_->value();
    }
    ConfigBridge::instance().markDirty();
}

void AutoFlashPage::refreshArea() {
    const auto state = runtime::readAimOverlay();
    const auto now = std::chrono::steady_clock::now();
    int resolution;
    {
        std::lock_guard<std::recursive_mutex> lock(configMutex);
        resolution = config.detection_resolution;
    }
    if (!state.valid || !state.engaged || state.ts.time_since_epoch().count() == 0 ||
        now - state.ts > std::chrono::milliseconds(250) || resolution <= 0) {
        currentArea_->setText(editingMode_==1?QStringLiteral("世界距离模式：等待热键激活与有效锁定；距离未知时不触发。"):QStringLiteral("当前锁定目标面积：—"));
        return;
    }
    if (state.flash_class_id < 0) {
        currentArea_->setText(editingMode_==1?QStringLiteral("当前爆闪判定：无有效米数。请检查世界模型开关、标定参数档及靶场/实战类别映射。"):QStringLiteral("当前爆闪判定：没有符合类别和范围的检测框"));
        return;
    }
    if(editingMode_==1){
        currentArea_->setText(QStringLiteral("距离模式：类别 %1 · 约 %2 m / 触发上限 %3 m").arg(state.flash_class_id).arg(state.flash_distance_meters,0,'f',1).arg(state.flash_distance_limit,0,'f',1));return;
    }
    currentArea_->setText(QStringLiteral("任一部位达标即可爆闪：类别 %1，当前 %2 % / 阈值 %3 %")
        .arg(state.flash_class_id).arg(state.flash_area_percent, 0, 'f', 1)
        .arg(state.flash_threshold_percent, 0, 'f', 1));
}
