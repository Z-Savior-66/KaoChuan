#include "remote/LanTuningServer.h"
#include <QTcpServer>
#include <QTcpSocket>
#include <QNetworkInterface>
#include <QRandomGenerator>
#include <QTimer>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QCryptographicHash>
#include <QMap>
#include <QVariant>
#include <cmath>
#include <mutex>
#include <type_traits>
#include "config/config.h"
#include "config/ConfigManager.h"
#include "config/config_bridge.h"
#include "config/config_profiles.h"
#include "overlay/app_log.h"
#include "runtime/config_snapshot.h"
#include "runtime/inference_session.h"
#include "runtime/ballistic_segments.h"
#include "pages/BloodyLibrary.h"
#include "mouse/am_trigger.h"
extern Config config;
extern std::recursive_mutex configMutex;
extern runtime::InferenceSession* g_inference_session;

namespace {
// One schema is used for rendering and validating updates. All edits are made
// to a candidate Config first; unknown keys and invalid values reject the batch.
struct Fields {
    QJsonArray schema;
    QJsonObject changes;
    QSet<QString> consumed;
    QString error;
    explicit Fields(QJsonObject patch = {}) : changes(std::move(patch)) {}

    template<class T> void number(const QString& key, const QString& label,
            const QString& section, T& value, double lo, double hi, double step) {
        constexpr bool integer = std::is_integral_v<T>;
        if (changes.contains(key)) {
            consumed.insert(key);
            const auto json = changes.value(key);
            const double n = json.toDouble();
            if (!json.isDouble() || !std::isfinite(n) || n < lo || n > hi ||
                (integer && std::floor(n) != n)) error = label + QStringLiteral("：数值超出范围或格式错误");
            else value = static_cast<T>(n);
        }
        schema.append(QJsonObject{{"key", key}, {"label", label}, {"section", section},
            {"type", "number"}, {"value", double(value)}, {"min", lo}, {"max", hi},
            {"step", step}, {"integer", integer}});
    }
    void boolean(const QString& key, const QString& label, const QString& section, bool& value) {
        if (changes.contains(key)) {
            consumed.insert(key);
            if (!changes.value(key).isBool()) error = label + QStringLiteral("：必须为开关值");
            else value = changes.value(key).toBool();
        }
        schema.append(QJsonObject{{"key", key}, {"label", label}, {"section", section},
            {"type", "boolean"}, {"value", value}});
    }
    void choice(const QString& key, const QString& label, const QString& section,
                std::string& value, const QStringList& options, const QStringList& labels = {}) {
        if (changes.contains(key)) {
            consumed.insert(key);
            if (!changes.value(key).isString() || !options.contains(changes.value(key).toString()))
                error = label + QStringLiteral("：选项已不存在，请刷新");
            else value = changes.value(key).toString().toStdString();
        }
        schema.append(QJsonObject{{"key", key}, {"label", label}, {"section", section},
            {"type", "choice"}, {"value", QString::fromStdString(value)},
            {"options", QJsonArray::fromStringList(options)}, {"optionLabels", QJsonArray::fromStringList(labels)}});
    }
    void text(const QString& key, const QString& label, const QString& section,
              std::string& value, int maxLen = 256) {
        if (changes.contains(key)) {
            consumed.insert(key);
            if (!changes.value(key).isString()) error = label + QStringLiteral("：必须为文本");
            else {
                const auto s = changes.value(key).toString();
                if (s.size() > maxLen) error = label + QStringLiteral("：文本过长");
                else value = s.toStdString();
            }
        }
        schema.append(QJsonObject{{"key", key}, {"label", label}, {"section", section},
            {"type", "text"}, {"value", QString::fromStdString(value)}, {"maxLength", maxLen}});
    }
    void disableLast(bool disabled) {
        if (!disabled) return;
        auto field = schema.last().toObject();
        field["disabled"] = true;
        if (changes.contains(field.value("key").toString()))
            error = field.value("label").toString() + QStringLiteral("：当前设置下不可编辑");
        schema.replace(schema.size() - 1, field);
    }
    template<class T> void range(const QString& key, const QString& label, const QString& section,
                                 T& low, T& high, double lo, double hi, double step) {
        number(key + ".min", label + QStringLiteral(" · 下限"), section, low, lo, hi, step);
        number(key + ".max", label + QStringLiteral(" · 上限"), section, high, lo, hi, step);
        if ((changes.contains(key + ".min") || changes.contains(key + ".max")) && low > high)
            error = label + QStringLiteral("：下限不能大于上限");
    }
    QString validate() const {
        if (!error.isEmpty()) return error;
        if (consumed.size() != changes.size()) return QStringLiteral("包含未知或不可修改的参数，请刷新页面");
        return {};
    }
};

QStringList allKeyIds() {
    QStringList out{QString(), "LeftMouseButton", "RightMouseButton", "MiddleMouseButton", "X1MouseButton", "X2MouseButton"};
    for (const auto& key : macros::keys()) out.append(QString::fromStdString(key.id));
    return out;
}

QStringList groups(const Config& c) {
    QStringList result;
    for (const auto& h : c.hotkeys) {
        const auto g = QString::fromStdString(h.group);
        if (!result.contains(g)) result.append(g);
    }
    return result;
}

void pidFields(Fields& f, control::RecoveredPidConfig& p, const QString& prefix, const QString& section, control::PidParameterBank& saved) {
    const QStringList algorithms{QStringLiteral("经典 PID"),QStringLiteral("观测 PID"),QStringLiteral("预测 PID")};
    std::string algorithm=algorithms[p.algorithm==4?2:control::runnablePidAlgorithm(p.algorithm)==int(control::PidAlgorithm::Observed)?1:0].toStdString();
    f.choice(prefix+"algorithm", QStringLiteral("控制方案"), section, algorithm, algorithms);
    const int nextAlgorithm=QString::fromStdString(algorithm)==algorithms[2]?4:QString::fromStdString(algorithm)==algorithms[1]?int(control::PidAlgorithm::Observed):int(control::PidAlgorithm::ClassicTest);
    if(nextAlgorithm!=p.algorithm)p=saved.select(p,nextAlgorithm);
    f.number(prefix+"kpX", "比例 Kp · X", section, p.kpX, 0, 50, .01);
    f.number(prefix+"kpY", "比例 Kp · Y", section, p.kpY, 0, 50, .01);
    if(p.algorithm!=int(control::PidAlgorithm::BallisticObserved))f.number(prefix+"kiX", "积分 Ki · X", section, p.kiX, 0, 10, .01);
    if(p.algorithm!=int(control::PidAlgorithm::BallisticObserved))f.number(prefix+"kiY", "积分 Ki · Y", section, p.kiY, 0, 10, .01);
    if(p.algorithm!=int(control::PidAlgorithm::BallisticObserved))f.number(prefix+"kdX", "微分 Kd · X", section, p.kdX, 0, 10, .01);
    if(p.algorithm!=int(control::PidAlgorithm::BallisticObserved))f.number(prefix+"kdY", "微分 Kd · Y", section, p.kdY, 0, 10, .01);
    f.number(prefix+"ffX", "速度前馈 FF · X", section, p.feedforwardX, 0, 10, .0005);
    f.number(prefix+"ffY", "速度前馈 FF · Y", section, p.feedforwardY, 0, 10, .0005);
    f.number(prefix+"motionPxX", "FF 鼠标换算 · X（px/count）", section, p.motionPixelsPerCountX, .02, 20, .01);
    f.number(prefix+"motionPxY", "FF 鼠标换算 · Y（px/count）", section, p.motionPixelsPerCountY, .02, 20, .01);
    f.number(prefix+"motionDelayMs", "FF 响应延迟（ms，-1 使用旧窗口）", section, p.motionDelayMs, -1, 200, 1);
    f.number(prefix+"deadzoneX", "死区半径 · X", section, p.deadzoneX, 0, 200, .5);
    f.number(prefix+"deadzoneY", "死区半径 · Y", section, p.deadzoneY, 0, 200, .5);
    f.number(prefix+"hardDeadzoneX", "XY 轴死区 · X（框宽 %）", section, p.hardDeadzoneX, 0, 100, .5);
    f.number(prefix+"hardDeadzoneY", "XY 轴死区 · Y（框高 %）", section, p.hardDeadzoneY, 0, 100, .5);
    f.number(prefix+"followX", "跟随补偿 · X", section, p.followX, 0, 50, .1);
    f.number(prefix+"followY", "跟随补偿 · Y", section, p.followY, 0, 50, .1);
    if(p.algorithm!=int(control::PidAlgorithm::BallisticObserved)&&p.algorithm!=int(control::PidAlgorithm::PredictiveObserved))f.number(prefix+"leadHalfBox", "提前量（半框宽倍数）", section, p.leadHalfBox, 0, control::kMaxLeadHalfBox, .01);
    if(p.algorithm==int(control::PidAlgorithm::BallisticObserved)){
        p=control::simpleBallisticProfile(p);
        f.number(prefix+"ballisticStrength","X 提前量（0关闭）",section,p.ballisticStrength,0,5,.005);
        f.number(prefix+"ballisticStrengthY","Y 提前量（0关闭）",section,p.ballisticStrengthY,0,5,.005);
    }
    if(p.algorithm==int(control::PidAlgorithm::PredictiveObserved)){
        const QString title=section+QStringLiteral(" · 预测");
        const QStringList modes{QStringLiteral("关闭"),QStringLiteral("开启"),QStringLiteral("开启，排除1倍")};
        const QStringList triggers{QStringLiteral("随瞄准热键"),QStringLiteral("仅开镜"),QStringLiteral("仅开火"),QStringLiteral("开镜或开火")};
        auto mode=modes[std::clamp(int(p.prediction.mode),0,2)].toStdString();
        auto trigger=triggers[std::clamp(int(p.prediction.trigger),0,3)].toStdString();
        f.choice(prefix+"prediction.mode","预测开关",title,mode,modes);
        f.choice(prefix+"prediction.trigger","触发方式",title,trigger,triggers);
        p.prediction.mode=float(modes.indexOf(QString::fromStdString(mode)));
        p.prediction.trigger=float(triggers.indexOf(QString::fromStdString(trigger)));
        control::upgradePrediction(p.prediction);
        for(int i=0;i<control::activePredictionScopes;++i){
            const auto m=QString::number(control::predictionMagnifications[i]);
            float x=p.prediction.x[i]==-1?p.leadHalfBox:p.prediction.x[i];
            const auto key=prefix+"prediction.x_"+m;
            f.number(key,m+QStringLiteral("倍 · X 提前量"),title,x,0,control::kMaxPredictionStrength,.005);
            if(f.changes.contains(key))p.prediction.x[i]=x;
            f.number(prefix+"prediction.y_"+m,m+QStringLiteral("倍 · Y 提前量"),title,p.prediction.y[i],0,control::kMaxPredictionStrength,.005);
            bool enabled=p.prediction.enabled[i]>0,nearEnabled=p.prediction.nearEnabled[i]>0;
            f.boolean(prefix+"prediction.enabled_"+m,m+QStringLiteral("倍 · 预测启用"),title,enabled);
            f.boolean(prefix+"prediction.near_enabled_"+m,m+QStringLiteral("倍 · 近处预测启用"),title,nearEnabled);
            p.prediction.enabled[i]=enabled?1:0;p.prediction.nearEnabled[i]=nearEnabled?1:0;
            f.number(prefix+"prediction.smoothing_"+m,m+QStringLiteral("倍 · 构建平滑"),title,p.prediction.scopeSmoothing[i],0,100,1);
            f.number(prefix+"prediction.response_"+m,m+QStringLiteral("倍 · 变向灵敏度"),title,p.prediction.scopeResponse[i],0,100,1);
            f.number(prefix+"prediction.near_reduction_"+m,m+QStringLiteral("倍 · 近处减量（%）"),title,p.prediction.scopeReduction[i],0,100,1);
            {
                f.number(prefix+"prediction.near_size_"+m,m+QStringLiteral("倍 · 近处参考（画高%）"),title,p.prediction.nearSize[i],0,100,.5);
                f.number(prefix+"prediction.far_size_"+m,m+QStringLiteral("倍 · 远处参考（画高%）"),title,p.prediction.farSize[i],0,100,.5);
                if(f.changes.contains(prefix+"prediction.near_size_"+m))p.prediction.nearClass[i]=-1;
                if(f.changes.contains(prefix+"prediction.far_size_"+m))p.prediction.farClass[i]=-1;
                if(p.prediction.nearSize[i]>0&&p.prediction.farSize[i]>0&&p.prediction.nearSize[i]<=p.prediction.farSize[i])
                    f.error=QStringLiteral("近处参考尺寸需要大于远处参考尺寸");
            }
        }
    }
    f.number(prefix+"maxPixel", "单帧限幅", section, p.smoothMaxPixel, 0, 1000, 1);
    f.number(prefix+"segment", "分段数", section, p.segment, 1, 10, .1);
    f.boolean(prefix+"segmentEnabled", "启用自定义分段（关闭时为 3）", section, p.segmentEnabled);
    control::enforceBallisticGains(p);
    saved.remember(p);
}

void triggerFields(Fields& f, TriggerParams& t, const QString& prefix, const QString& section) {
    f.boolean(prefix + "enabled", "启用自动扳机", section, t.trigger_enabled);

    const QStringList fireModes{QStringLiteral("单发点射"), QStringLiteral("爆发连射"),
                                QStringLiteral("区域连射")};
    auto fire = fireModes[std::clamp(int(boss::amFireMode(t.trigger_fire_mode, t.trigger_fire_duration)), 0, 2)].toStdString();
    f.choice(prefix + "fireMode", "开火模式", section, fire, fireModes);
    if (f.changes.contains(prefix + "fireMode"))
        t.trigger_fire_mode = fireModes.indexOf(QString::fromStdString(fire));

    f.number(prefix + "fireDelay", "首发延迟（ms）", section, t.trigger_fire_delay, 0, 2000, 5);
    f.number(prefix + "delayJitter", "首发延迟浮动（±ms）", section, t.trigger_delay_jitter_ms, 0, 500, 1);
    f.number(prefix + "fireDuration", "按住时长（ms）", section, t.trigger_fire_duration, 0, 2000, 5);
    f.number(prefix + "durationJitter", "按住时长浮动（±ms）", section, t.trigger_duration_jitter_ms, 0, 500, 1);
    f.number(prefix + "cooldown", "射击间隔 / 冷却（ms）", section, t.trigger_fire_interval, 0, 2000, 5);
    f.number(prefix + "cooldownJitter", "间隔随机浮动（±ms）", section, t.trigger_interval_jitter_ms, 0, 500, 1);
    if (int(boss::amFireMode(t.trigger_fire_mode, t.trigger_fire_duration)) == 1) {
        f.number(prefix + "burstCount", "爆发每轮连发数", section, t.trigger_burst_count, 1, 10, 1);
        f.number(prefix + "clickGap", "爆发发间间隔（ms）", section, t.trigger_click_gap_ms, -1, 500, 5);
        f.number(prefix + "clickGapJitter", "爆发发间浮动（±ms）", section, t.trigger_click_gap_jitter_ms, -1, 200, 1);
    }
    f.number(prefix + "lossDelay", "离区防抖宽限（ms）", section, t.trigger_loss_delay_ms, 0, 1000, 5);
    f.number(prefix + "confirmFrames", "连续命中确认帧数", section, t.trigger_confirm_frames, 1, 5, 1);
    f.boolean(prefix + "clickUntilRelease", "开第一枪后连点至松开热键", section, t.trigger_click_until_release);

    const QStringList prioModes{QStringLiteral("先到先打"), QStringLiteral("严格高优")};
    auto prio = prioModes[std::clamp(t.trigger_priority_mode, 0, 1)].toStdString();
    f.choice(prefix + "priorityMode", "多类别优先级", section, prio, prioModes);
    if (f.changes.contains(prefix + "priorityMode"))
        t.trigger_priority_mode = prioModes.indexOf(QString::fromStdString(prio));
    f.number(prefix + "minZonePx", "最小命中区兜底（px）", section, t.trigger_min_zone_px, 0, 100, 1);
    f.number(prefix + "yPercent", "默认命中区比例（%）", section, t.trigger_y_percent, 10, 1000, 5);

    const QStringList stopModes{QStringLiteral("关闭"), QStringLiteral("定时屏蔽移动键"),
                                QStringLiteral("持续屏蔽移动键"), QStringLiteral("无缝急停")};
    auto sMode = stopModes[std::clamp(t.trigger_auto_stop, 0, 3)].toStdString();
    f.choice(prefix + "autoStopMode", "自动急停", section, sMode, stopModes);
    if (f.changes.contains(prefix + "autoStopMode"))
        t.trigger_auto_stop = stopModes.indexOf(QString::fromStdString(sMode));
    if (t.trigger_auto_stop == 1) {
        f.number(prefix + "stopBefore", "急停前置（ms）", section, t.trigger_stop_before_ms, 0, 1000, 5);
        f.number(prefix + "stopAfter", "急停保持（ms）", section, t.trigger_stop_after_ms, 0, 1000, 5);
    } else if (t.trigger_auto_stop == 3) {
        f.number(prefix + "stopRestore", "无缝急停恢复（ms）", section, t.trigger_stop_restore_ms, 0, 2000, 5);
    }

    const QStringList scopeModes{QStringLiteral("关闭"), QStringLiteral("点按右键"),
                                 QStringLiteral("长按右键"), QStringLiteral("智能长按")};
    const int scopeIdx = t.trigger_auto_scope == 4 ? 3 : std::clamp(t.trigger_auto_scope, 0, 2);
    auto scMode = scopeModes[scopeIdx].toStdString();
    f.choice(prefix + "autoScopeMode", "自动开镜", section, scMode, scopeModes);
    if (f.changes.contains(prefix + "autoScopeMode")) {
        const int idx = scopeModes.indexOf(QString::fromStdString(scMode));
        t.trigger_auto_scope = idx == 3 ? 4 : idx;
    }
    if (t.trigger_auto_scope != 0)
        f.number(prefix + "scopeDelay", "开镜稳定等待（ms）", section, t.trigger_scope_delay_ms, 0, 2000, 10);

    f.boolean(prefix + "switch31", "开火后自动 3-1 切枪", section, t.trigger_weapon_switch31);
    if (t.trigger_weapon_switch31)
        f.number(prefix + "switch31Delay", "切枪延迟（ms）", section, t.trigger_switch31_delay_ms, 0, 2000, 5);

    const QStringList trigModes{QStringLiteral("常规扳机"), QStringLiteral("正身闪打回位"), QStringLiteral("背身旋转搜索")};
    auto tMode = trigModes[std::clamp(t.trigger_mode, 0, 2)].toStdString();
    f.choice(prefix + "mode", "高级路线 · 闪打", section, tMode, trigModes);
    if (f.changes.contains(prefix + "mode")) t.trigger_mode = trigModes.indexOf(QString::fromStdString(tMode));

    if (t.trigger_mode == 1) {
        const QString snapSec = section + QStringLiteral(" · 正身闪打回位");
        f.number(prefix + "flashDisappear", "目标消失确认（ms）", snapSec, t.trigger_flash_disappear_ms, 0, 2000, 10);
        f.number(prefix + "returnSpeed", "回位速度（counts/s）", snapSec, t.trigger_return_counts_per_second, 12000, 40000, 1000);
        f.number(prefix + "returnYPercent", "Y 轴回拉比例（%）", snapSec, t.trigger_return_y_percent, 0, 150, 5);
    } else if (t.trigger_mode == 2) {
        const QString spinSec = section + QStringLiteral(" · 背身旋转搜索");
        f.number(prefix + "flashDisappear", "目标消失确认（ms）", spinSec, t.trigger_flash_disappear_ms, 0, 2000, 10);
        f.number(prefix + "spinCountsPerTurn", "360° 对应计数", spinSec, t.trigger_spin_counts_per_turn, 100, 200000, 500);
        f.number(prefix + "spinStepDeg", "每段转角（°）", spinSec, t.trigger_spin_step_degrees, 1, 180, 5);
        f.number(prefix + "spinStepMs", "每段转动耗时（ms）", spinSec, t.trigger_spin_step_ms, 10, 1000, 5);
        f.number(prefix + "spinHoldMs", "停留识别（ms）", spinSec, t.trigger_spin_hold_ms, 0, 10000, 50);
    }
}

void hotkeyFields(Fields& f, HotkeyProfile& h) {
    const QString base = QStringLiteral("瞄准与 FOV");
    const QStringList aimSources{QStringLiteral("画面中心"), QStringLiteral("准星找色"),
                                 QStringLiteral("镭射找色"), QStringLiteral("弹道压枪"),
                                 QStringLiteral("类别替代")};
    auto source = aimSources[int(aimSourceOf(h))].toStdString();
    f.choice("aimSource", "当前热键使用", "瞄准方式", source, aimSources);
    if (f.changes.contains("aimSource") && f.error.isEmpty())
        setAimSource(h, static_cast<HotkeyAimSource>(aimSources.indexOf(QString::fromStdString(source))));
    f.boolean("anchor.nearestY", "Y 轴就近锁点", "瞄准类别 (优先级排序)", h.ctl_nearest_y);
    const auto keyList = allKeyIds();
    f.text("hotkeyName", "热键名称", base, h.name, 64);
    f.text("hotkeyGroup", "所属分组", base, h.group, 64);
    f.boolean("hotkeyEnabled", "启用此热键配置", base, h.enabled);
    f.boolean("keysChord", "组合键（需同时按下全部绑定键）", base, h.keys_chord);
    f.choice("primarySelectKey", "切换到默认 PID 档按键", base, h.primary_select_key, keyList);
    f.choice("secondarySelectKey", "切换到第二套 PID 档按键", base, h.secondary_select_key, keyList);
    f.choice("activationKey", "同键互斥激活按键", base, h.activation_key, keyList);
    f.boolean("enabled", "启用瞄准控制器", base, h.ctl_enabled);
    f.boolean("crosshair", "使用准星找色", base, h.crosshair_detect_enabled);
    f.boolean("laser", "使用镭射找色", base, h.laser_detect_enabled);
    if (f.changes.value("laser") == QJsonValue(true)) setAimSource(h, HotkeyAimSource::Laser);
    else if (f.changes.value("crosshair") == QJsonValue(true)) setAimSource(h, HotkeyAimSource::Crosshair);
    if (h.crosshair_detect_enabled && h.laser_detect_enabled) h.laser_detect_enabled = false;

    TriggerParams primaryTrig = triggerParamsOf(h);
    triggerFields(f, primaryTrig, "trigger.", QStringLiteral("自动扳机"));
    applyTriggerParams(h, primaryTrig);

    f.boolean("secondaryTrigger.custom", "第二套参数使用独立扳机设置", QStringLiteral("第二套扳机"), h.secondary_trigger_custom);
    triggerFields(f, h.secondary_trigger, "secondaryTrigger.", QStringLiteral("第二套扳机"));

    for (size_t i = 0; i < h.trigger_classes.size(); ++i) {
        auto& tc = h.trigger_classes[i];
        const auto prefix = QStringLiteral("triggerClass.%1.").arg(i);
        const auto title = QStringLiteral("扳机类别 %1 · 优先级 %2").arg(tc.class_id).arg(i + 1);
        f.number(prefix + "x", "中心 X（0 左 / 1 右）", title, tc.x_offset, 0, 1, .01);
        f.number(prefix + "y", "中心 Y（0 底 / 1 顶）", title, tc.y_offset, -1, 3, .01);
        f.number(prefix + "rangeX", "触发宽度（框宽 %）", title, tc.range_x_percent, 1, 200, 1);
        f.number(prefix + "rangeY", "触发高度（框高 %）", title, tc.range_y_percent, 1, 200, 1);
    }

    f.number("fovX", "FOV 矩形宽度", base, h.fovX, 1, 4096, 1);
    f.number("fovY", "FOV 矩形高度", base, h.fovY, 1, 4096, 1);
    f.number("aimDelayMs", "延迟瞄准（目标与热键同时生效后，ms）", base, h.aim_delay_ms, 0, 2000, 10);
    f.number("targetSwitchDelayMs","转火延迟（ms）",base,h.target_switch_delay_ms,0,5000,10);
    f.boolean("weakY.enabled","开火 Y 轴弱化",base,h.y_weakening_enabled);
    f.number("weakY.top","Y 弱化区上边界（框底向上%）",base,h.y_weakening_top_percent,0,100,1);
    f.number("weakY.bottom","Y 弱化区下边界（框底向上%）",base,h.y_weakening_bottom_percent,0,100,1);
    f.number("weakY.returnStrength","Y 弱化回弹强度",base,h.y_weakening_return_strength,0,1,.05);
    if(h.y_weakening_bottom_percent>h.y_weakening_top_percent)f.error=QStringLiteral("Y 轴弱化下边界不能高于上边界");
    f.boolean("weakX.enabled","开火 X 轴弱化",base,h.x_weakening_enabled);
    f.number("weakX.left","X 弱化区左边界（框左向右%）",base,h.x_weakening_left_percent,0,100,1);
    f.number("weakX.right","X 弱化区右边界（框左向右%）",base,h.x_weakening_right_percent,0,100,1);
    f.number("weakX.returnStrength","X 弱化回弹强度",base,h.x_weakening_return_strength,0,1,.05);
    if(h.x_weakening_left_percent>h.x_weakening_right_percent)f.error=QStringLiteral("X 轴弱化左边界不能大于右边界");
    f.boolean("maskX", "瞄准目标时屏蔽 X 轴（真实鼠标输入）", base, h.mask_x);
    f.boolean("maskY", "瞄准目标时屏蔽 Y 轴（真实鼠标输入）", base, h.mask_y);
    f.number("maskDelayMs", "延迟屏蔽 XY（开始瞄准后，ms）", base, h.mask_delay_ms, 0, 5000, 10);
    f.boolean("unlockX", "解锁 X 轴（程序不横向瞄准）", base, h.unlock_x);
    f.boolean("unlockY", "解锁 Y 轴（程序不纵向瞄准）", base, h.unlock_y);
    f.boolean("autoFlash", "此热键允许自动爆闪", base, h.auto_flash_enabled);
    f.boolean("headBodyFusion", "此热键允许头身融合", base, h.head_body_fusion_enabled);
    f.boolean("main.distanceAim", "允许距离分段瞄点", "主参数 · PID", h.world_distance_aim_allowed[0]);
    f.boolean("secondary.distanceAim", "允许距离分段瞄点", "第二套参数 · PID", h.world_distance_aim_allowed[1]);
    f.boolean("scope.distanceAim", "允许距离分段瞄点", "开镜参数 · PID", h.world_distance_aim_allowed[2]);
    f.number("unlockYDelayMs", "延迟解锁 Y（识别目标并按热键后，ms）", base,
             h.unlock_y_delay_ms, 0, 5000, 10);
    f.boolean("blockSecondKeyOnly", "仅屏蔽组合第二键", base, h.block_second_key_only);
    f.boolean("blockHotkey", "屏蔽瞄准热键", base, h.block_hotkey);
    f.boolean("dynamic.enabled", "启用动态 FOV", "动态 FOV", h.dynamic_fov_enabled);
    f.number("dynamic.size", "缩小后的 FOV 边长", "动态 FOV", h.dynamic_fov_size, 1, 4096, 1);
    f.number("dynamic.shrink", "缩小等待时间（ms）", "动态 FOV", h.dynamic_fov_shrink_ms, 0, 2000, 10);
    f.number("dynamic.expand", "放大等待时间（ms）", "动态 FOV", h.dynamic_fov_expand_ms, 0, 2000, 10);
    pidFields(f, h.recovered_pid, "main.", "主参数 · PID",h.pid_parameters[0]);
    pidFields(f, h.recovered_secondary_pid, "secondary.", "第二套参数 · PID",h.pid_parameters[1]);
    bool scope = h.scope_ctl_enabled != 0;
    f.boolean("scope.enabled", "自动开镜时使用独立参数", "开镜参数 · PID", scope);
    if (f.changes.contains("scope.enabled")) h.scope_ctl_enabled = scope ? 1 : 0;
    pidFields(f, h.recovered_scope_pid, "scope.", "开镜参数 · PID",h.pid_parameters[2]);

    const QString pathSec = QStringLiteral("瞄准轨迹");
    const QStringList pathModes{QStringLiteral("直线"), QStringLiteral("贝塞尔曲线"), QStringLiteral("随机扰动"),
                                QStringLiteral("风阻拟人"), QStringLiteral("自定义轨迹"), QStringLiteral("神经网络曲线")};
    auto pathMode = pathModes[std::clamp(h.aim_path_mode, 0, 5)].toStdString();
    f.choice("path.mode", "轨迹模式", pathSec, pathMode, pathModes);
    if (f.changes.contains("path.mode")) h.aim_path_mode = pathModes.indexOf(QString::fromStdString(pathMode));
    f.number("path.influence", "轨迹影响强度（%）", pathSec, h.aim_path_influence, 0, 100, 1);
    if (h.aim_path_mode == 1) {
        f.number("path.cx1", "贝塞尔控制点 X1", pathSec, h.aim_path_bezier_cx1, -2, 2, .05);
        f.number("path.cy1", "贝塞尔控制点 Y1", pathSec, h.aim_path_bezier_cy1, -2, 2, .05);
        f.number("path.cx2", "贝塞尔控制点 X2", pathSec, h.aim_path_bezier_cx2, -2, 2, .05);
        f.number("path.cy2", "贝塞尔控制点 Y2", pathSec, h.aim_path_bezier_cy2, -2, 2, .05);
    } else if (h.aim_path_mode == 2) {
        f.number("path.randomAmp", "随机扰动幅度", pathSec, h.aim_path_random_amplitude, 0, 2, .01);
    } else if (h.aim_path_mode == 3) {
        f.number("path.windGravity", "引力强度", pathSec, h.aim_path_wind_gravity, 0, 50, .5);
        f.number("path.windWind", "风力强度", pathSec, h.aim_path_wind_wind, 0, 50, .5);
        f.number("path.windStep", "最大步长", pathSec, h.aim_path_wind_step, 1, 100, .5);
        f.number("path.windDistance", "收束距离", pathSec, h.aim_path_wind_distance, 1, 100, .5);
        f.number("path.windThreshold", "风阻阈值", pathSec, h.aim_path_wind_threshold, 1, 100, 1);
    }

    const QStringList motionModes{QStringLiteral("固定"), QStringLiteral("随机游走"), QStringLiteral("平滑往返")};
    auto mMode = motionModes[std::clamp(h.ctl_aim_motion_mode, 0, 2)].toStdString();
    f.choice("anchor.motionMode", "瞄点移动方式", "默认瞄点", mMode, motionModes);
    if (f.changes.contains("anchor.motionMode")) h.ctl_aim_motion_mode = motionModes.indexOf(QString::fromStdString(mMode));
    f.number("anchor.motionSpeed", "瞄点移动速度（%）", "默认瞄点", h.ctl_aim_motion_speed_percent, 1, 500, 5);
    f.boolean("anchor.regionsEnabled", "启用分区域瞄点", "默认瞄点", h.ctl_regions_enabled);
    f.boolean("anchor.regionClassMode", "按头/身类别分区", "默认瞄点", h.ctl_region_class_mode);
    f.number("anchor.regionSwitchDelay", "分区切换延迟（ms）", "默认瞄点", h.ctl_region_switch_delay_ms, 0, 5000, 10);
    f.number("anchor.regionSwitchSpeed", "分区切换速度（%）", "默认瞄点", h.ctl_region_switch_speed_percent, 1, 500, 5);
    f.boolean("anchor.recoilEnabled", "启用瞄点压枪", "默认瞄点", h.aimpoint_recoil_enabled);

    const QStringList offsetUnits{QStringLiteral("按比例"),QStringLiteral("按像素")};
    auto unit=offsetUnits[h.ctl_offset_mode==1?1:0].toStdString();f.choice("anchor.mode","XY 偏移模式","默认瞄点",unit,offsetUnits);h.ctl_offset_mode=unit==offsetUnits[1].toStdString()?1:0;
    if(h.ctl_offset_mode==1){
        f.range("anchor.pixelX","X 偏移（px，正数向右）","默认瞄点",h.ctl_pixel_x_min,h.ctl_pixel_x_max,-4096,4096,1);
        f.range("anchor.pixelY","Y 偏移（px，正数向上）","默认瞄点",h.ctl_pixel_y_min,h.ctl_pixel_y_max,-4096,4096,1);
    }else {
    f.range("anchor.x", "瞄点 X（0 左 / 1 右）", "默认瞄点", h.ctl_x_offset, h.ctl_x_offset_max, 0, 1, .01);
    f.range("anchor.y", "瞄点 Y（0 底 / 1 顶）", "默认瞄点", h.ctl_y_offset, h.ctl_y_offset_max, -1, 3, .01);
    }
    for (size_t i = 0; i < h.aim_classes.size(); ++i) {
        auto& a = h.aim_classes[i];
        const auto prefix = QString("class.%1.").arg(i);
        const auto title = QStringLiteral("类别 %1 · 优先级 %2").arg(a.class_id).arg(i+1);
        auto unit=offsetUnits[a.offset_mode==1?1:0].toStdString();f.choice(prefix+"offsetMode","XY 偏移模式",title,unit,offsetUnits);a.offset_mode=unit==offsetUnits[1].toStdString()?1:0;
        if(a.offset_mode==1){f.range(prefix+"pixelX","X 偏移（px，正数向右）",title,a.pixel_x_min,a.pixel_x_max,-4096,4096,1);f.range(prefix+"pixelY","Y 偏移（px，正数向上）",title,a.pixel_y_min,a.pixel_y_max,-4096,4096,1);}
        else {f.range(prefix+"x", "瞄点 X", title, a.x_offset, a.x_offset_max, 0, 1, .01);f.range(prefix+"y", "瞄点 Y", title, a.y_offset, a.y_offset_max, -1, 3, .01);}
        f.boolean(prefix+"weakY","本类别允许 Y 轴弱化",title,a.y_weakening_enabled);
        f.boolean(prefix+"weakX","本类别允许 X 轴弱化",title,a.x_weakening_enabled);
        f.number(prefix+"confidence", "最低置信度（0 跟随全局）", title, a.min_conf, 0, 1, .01);
    }
}

void aimSourceFields(Fields& f, Config& c, int index) {
    auto& hotkey = c.hotkeys[index];
    if (aimSourceOf(hotkey) == HotkeyAimSource::Ballistic) {
        QStringList ids{QString()}, labels{QStringLiteral("未选择")};
        for (size_t i = 0; i < c.aimpoint_recoil_profiles.size(); ++i) {
            const auto& plan = c.aimpoint_recoil_profiles[i];
            if (plan.steps.empty()) continue;
            ids.append(QStringLiteral("c:%1").arg(i + 1));
            labels.append(QString::fromStdString(plan.name));
        }
        for (const auto& entry : bloody_library::builtins()) {
            const auto id = "b:" + entry.path;
            ids.append(QString::fromStdString(id));
            labels.append(QString::fromStdString(bloody_library::builtinProfile(c, id, entry).name));
        }
        f.choice("ballistic.plan", "当前热键的弹道", "弹道压枪", hotkey.ballistic_plan, ids, labels);
    }
    const auto source = aimSourceOf(hotkey);
    if (source != HotkeyAimSource::Crosshair && source != HotkeyAimSource::ClassCrosshair) return;
    auto profile = crosshairProfileFor(c, index);
    if (source == HotkeyAimSource::ClassCrosshair) {
        f.number("crosshair.classId", "模型准星类别 ID（-1 未指定）", "类别替代", profile.crosshair_class_id, -1, 65535, 1);
        f.number("crosshair.classOffsetX", "准星 X 偏移（px，正数向右）", "类别替代", profile.crosshair_class_offset_x, -512, 512, .5);
        f.number("crosshair.classOffsetY", "准星 Y 偏移（px，正数向下）", "类别替代", profile.crosshair_class_offset_y, -512, 512, .5);
        f.number("crosshair.classMinConf", "准星类别置信度（0 跟随全局）", "类别替代", profile.crosshair_class_min_conf, 0, 1, .05);
        f.number("crosshair.classFovW", "准星识别 FOV 宽（0 全图，px）", "类别替代", profile.crosshair_class_fov_w, 0, 4096, 10);
        f.number("crosshair.classFovH", "准星识别 FOV 高（0 全图，px）", "类别替代", profile.crosshair_class_fov_h, 0, 4096, 10);
        f.boolean("crosshair.classColorEnhance", "启用准星找色增强（类别为主，找色为辅）", "类别替代", profile.crosshair_class_color_enhance);
        if (!profile.crosshair_class_color_enhance) {
            for (const auto& key : f.consumed) {
                if (!key.startsWith("crosshair.")) continue;
                hotkey.crosshair = std::move(profile);
                hotkey.crosshair_profile_configured = true;
                break;
            }
            return;
        }
    }
    f.number("crosshair.width", "宽度（px）", "取样区域", profile.crosshair_rect_w, 4, 256, 1);
    f.number("crosshair.height", "高度（px）", "取样区域", profile.crosshair_rect_h, 4, 256, 1);
    f.number("crosshair.offsetY", "垂直偏移（px）", "取样区域", profile.crosshair_offset_y, -2048, 2048, 1);
    f.boolean("crosshair.fullRange", "全图范围找色", "取样区域", profile.crosshair_full_range);
    f.number("crosshair.maxDevX", "最大水平偏差（%）", "取样区域", profile.crosshair_max_deviation_x_percent, 0, 100, 1);
    f.number("crosshair.maxDevY", "最大垂直偏差（%）", "取样区域", profile.crosshair_max_deviation_y_percent, 0, 100, 1);
    f.number("crosshair.algorithm", "准星找色算法（编号）", "找色参数", profile.crosshair_algorithm, 0, 4, 1);
    f.number("crosshair.pixels", "最小像素阈值", "找色参数", profile.crosshair_min_pixel_count, 1, 200, 1);
    f.number("crosshair.close", "闭合滤波半径", "找色参数", profile.crosshair_close_radius, 0, 7, 1);
    f.number("crosshair.activationDelay", "激活延迟（ms）", "找色参数", profile.crosshair_activation_delay_ms, 0, 2000, 10);
    f.boolean("crosshair.forceNew", "强制使用新找色结果", "找色参数", profile.crosshair_force_new_result);
    f.boolean("crosshair.sameFrame", "要求与检测同帧", "找色参数", profile.crosshair_require_same_frame);
    f.number("crosshair.cacheFrames", "准星缓存帧数", "找色参数", profile.crosshair_cache_frames, 0, 30, 1);
    f.boolean("crosshair.optimize", "启用找色优化", "找色参数", profile.crosshair_optimization_enabled);
    f.boolean("crosshair.freqEnabled", "启用频率倍增", "找色参数", profile.crosshair_frequency_enabled);
    f.number("crosshair.freqMultiplier", "频率倍率", "找色参数", profile.crosshair_frequency_multiplier, .1, 10, .1);
    for (size_t i = 0; i < profile.crosshair_colors.size(); ++i) {
        auto& color = profile.crosshair_colors[i];
        const auto prefix = QStringLiteral("crosshair.color.%1.").arg(i);
        const auto title = QStringLiteral("颜色 %1 · %2").arg(i + 1).arg(QString::fromStdString(color.name));
        f.boolean(prefix + "enabled", "启用颜色", title, color.enabled);
        f.range(prefix + "h", "色相 H", title, color.h_low, color.h_high, 0, 179, 1);
        f.range(prefix + "s", "饱和度 S", title, color.s_min, color.s_max, 0, 255, 1);
        f.range(prefix + "v", "亮度 V", title, color.v_min, color.v_max, 0, 255, 1);
    }
    for (const auto& key : f.consumed) {
        if (!key.startsWith("crosshair.")) continue;
        hotkey.crosshair = std::move(profile);
        hotkey.crosshair_profile_configured = true;
        break;
    }
}

void globalFields(Fields& f, Config& c) {
    QStringList allKeys{QString(),"LeftMouseButton","RightMouseButton","MiddleMouseButton","X1MouseButton","X2MouseButton"};
    for(const auto& key:macros::keys()) allKeys.append(QString::fromStdString(key.id));

    f.boolean("ballistic.master", "启用弹道压枪", "默认触发键与智能联动", c.recoil_global_enabled);
    f.boolean("ballistic.requireAim", "触发瞄准开始压枪", "默认触发键与智能联动", c.recoil_require_aim_trigger);
    f.boolean("ballistic.linkage", "启用智能联动", "默认触发键与智能联动", c.recoil_link_enabled);
    f.choice("ballistic.input", "默认压枪触发键", "默认触发键与智能联动", c.recoil_global_input, allKeys);
    f.boolean("ballistic.allKeys", "所有热键均允许全局压枪", "默认触发键与智能联动", c.recoil_global_all_keys);
    f.number("ballistic.speed", "默认瞄点压枪速度（px/s）", "默认瞄点压枪", c.aimpoint_recoil_speed_px_s, 0, 2000, 1);
    f.number("ballistic.maxPx", "默认瞄点最大位移（px）", "默认瞄点压枪", c.aimpoint_recoil_max_px, 0, 1000, 1);
    f.number("ballistic.angle", "默认瞄点压枪角度（°）", "默认瞄点压枪", c.aimpoint_recoil_angle_deg, -180, 180, 1);
    f.boolean("ballistic.resetOnTarget", "换目标时重置压枪位移", "默认瞄点压枪", c.aimpoint_recoil_reset_on_target);
    f.choice("ballistic.fireKey", "默认瞄点压枪触发键", "默认瞄点压枪", c.aimpoint_recoil_fire_key, allKeys);

    const QStringList modes{QStringLiteral("检测框面积（%）"), QStringLiteral("世界模型距离（米）")};
    auto flashMode = modes[c.auto_flash_mode == 1 ? 1 : 0].toStdString();
    f.boolean("flash.enabled", "启用自动爆闪（总开关）", "自动爆闪", c.auto_flash_enabled);
    f.choice("flash.key", "爆闪触发键", "自动爆闪", c.auto_flash_key, allKeys);
    f.choice("flash.mode", "判断模式", "自动爆闪", flashMode, modes);
    const bool distance = QString::fromStdString(flashMode) == modes[1];
    c.auto_flash_mode = distance ? 1 : 0;
    auto& rules = distance ? c.auto_flash_distance_rules : c.auto_flash_rules;
    const bool perClass = runtime::hasFlashClassRules(rules);
    auto& threshold = distance ? c.auto_flash_distance_meters : c.auto_flash_area_percent;
    f.number("flash.threshold", "触发设定（% / m）", "自动爆闪", threshold, .1, distance ? 10000. : 100., .1);
    f.disableLast(perClass);
    f.number("flash.confirm", "触发确认时间 ms", "自动爆闪", c.auto_flash_confirmation_ms, 0, 5000, 10);
    f.disableLast(perClass);
    f.number("flash.press", "触发按键按下时长 ms", "自动爆闪", c.auto_flash_press_ms, 1, 10000, 5);
    f.number("flash.cooldown", "爆闪冷却 ms", "自动爆闪", c.auto_flash_cooldown_ms, 0, 60000, 10);
    for (auto& rule : rules) {
        if (rule.class_id < 0) continue;
        const auto section = QStringLiteral("类别触发规则 · 类别 %1").arg(rule.class_id);
        const auto prefix = QStringLiteral("flash.class.%1.").arg(rule.class_id);
        f.number(prefix + "threshold", "触发设定（% / m）", section, rule.area_percent, .1, distance ? 10000. : 100., .1);
        f.number(prefix + "confirm", "触发确认时间 ms", section, rule.confirmation_ms, 0, 5000, 10);
    }

    f.boolean("diskLogs","写入运行日志","监控与显示",c.disk_logs_enabled);
    f.boolean("monitor.showWindow", "显示检测预览窗口", "监控与显示", c.show_window);
    f.boolean("monitor.showStatusText", "预览叠加状态文字", "监控与显示", c.show_preview_status_text);
    f.boolean("monitor.showDeadzone", "预览显示死区圆", "监控与显示", c.show_deadzone);
    f.boolean("monitor.showPercentDeadzone", "预览显示框占比死区", "监控与显示", c.show_percent_deadzone);
    f.boolean("monitor.showFps", "预览显示帧率 FPS", "监控与显示", c.show_fps);
    f.boolean("monitor.macroEnabled", "启用按键宏", "宏与脚本", c.macro_enabled);
    f.boolean("monitor.macroPrograms", "启用宏程序", "宏与脚本", c.macro_programs_enabled);
    f.boolean("monitor.luaEnabled", "启用 Lua 脚本", "宏与脚本", c.lua_enabled);

    f.boolean("capture.enabled", "启用自动采集", "自动采集", c.auto_capture_enabled);
    f.boolean("capture.onDetection", "识别到目标时采集", "自动采集", c.auto_capture_on_detection);
    f.boolean("capture.aimOnly", "按住瞄准热键时采集（不看置信度）", "自动采集", c.auto_capture_aim_only);
    f.boolean("capture.triggerOnly", "自动扳机开火时采集（不看置信度）", "自动采集", c.auto_capture_trigger_only);
    bool filterConf = !c.auto_capture_any_detection;
    f.boolean("capture.filterConf", "识别采集按置信度区间筛选", "自动采集", filterConf);
    if (f.changes.contains("capture.filterConf")) c.auto_capture_any_detection = !filterConf;
    f.number("capture.minConf", "最低置信度（≥ 此值才采集）", "自动采集", c.auto_capture_min_conf, 0.0, 1.0, .01);
    f.number("capture.maxConf", "最高置信度（> 此值不采集）", "自动采集", c.auto_capture_max_conf, 0.0, 1.0, .01);
    if (c.auto_capture_min_conf > c.auto_capture_max_conf)
        std::swap(c.auto_capture_min_conf, c.auto_capture_max_conf);
    f.number("capture.cooldownMs", "采集冷却（ms）", "自动采集", c.auto_capture_cooldown_ms, 0, 60000, 50);
    f.boolean("capture.saveLabel", "同步保存 TXT 标注", "自动采集", c.auto_capture_save_label);

    f.boolean("optics.auto","自动识别开镜倍镜","倍镜识别",c.optic_auto_enabled);
    f.boolean("optics.listener","监听变倍镜热键","倍镜识别",c.optic_zoom_listener_enabled);
    f.boolean("optics.ads.enabled","指定开镜键","倍镜识别",c.optic_ads_key_enabled);
    f.choice("optics.ads.key","游戏内开镜键","倍镜识别",c.optic_ads_key,allKeys);
    f.boolean("optics.ads.toggle","点按开镜（关闭为长按）","倍镜识别",c.optic_ads_key_toggle);
    f.choice("optics.key","游戏内变倍键","倍镜识别",c.optic_zoom_key,allKeys);
    f.choice("optics.resetKey","2–4 倍归位键","倍镜识别",c.optic_zoom_reset_key,allKeys);

    f.choice("activeGroup", "当前生效的热键分组", "运行分组", c.active_hotkey_group, groups(c));
    f.number("confidence", "置信度阈值", "识别参数", c.confidence_threshold, .01, 1, .01);
    f.number("nms", "NMS 阈值", "识别参数", c.nms_threshold, 0, 1, .01);
    f.boolean("small.enabled", "启用小目标增强", "识别参数", c.small_target_enabled);
    f.number("small.confidence", "小目标置信度", "识别参数", c.small_target_confidence, .01, 1, .01);
    f.number("small.area", "小目标面积比例", "识别参数", c.small_target_area_frac, .001, .1, .001);
    f.number("target.hysteresis", "选靶滞回倍率", "选靶与过滤", c.target_hysteresis_ratio, 1, 5, .05);
    f.number("target.maxDistance", "最大锁敌距离（px，0 不限）", "选靶与过滤", c.target_max_distance_px, 0, 4096, 10);

    const QStringList buckets{QStringLiteral("忽略删除"), QStringLiteral("仅过滤"), QStringLiteral("参与瞄准")};
    for (size_t i = 0; i < c.class_filters.size(); ++i) {
        auto& cf = c.class_filters[i];
        const auto key = QStringLiteral("classFilter.%1").arg(i);
        const auto label = QStringLiteral("类别 %1（%2）").arg(cf.class_id).arg(QString::fromStdString(cf.class_name));
        auto bVal = buckets[std::clamp(int(cf.bucket), 0, 2)].toStdString();
        f.choice(key, label, "类别归属", bVal, buckets);
        if (f.changes.contains(key)) cf.bucket = static_cast<ClassBucket>(buckets.indexOf(QString::fromStdString(bVal)));
    }

    f.boolean("fusion.enabled", "启用头身融合（总开关）", "头身融合", c.head_body_fusion_enabled);
    f.number("fusion.headClass", "头部类别 ID（-1 未指定）", "头身融合", c.head_body_head_class_id, -1, 255, 1);
    f.number("fusion.bodyClass", "身体类别 ID（-1 未指定）", "头身融合", c.head_body_body_class_id, -1, 255, 1);

    f.boolean("world.enabled", "启用世界模型", "世界模型", c.world.enabled);
    f.boolean("world.showScene", "显示世界场景叠加", "世界模型", c.world.showScene);
    const QStringList worldModes{QStringLiteral("2D 记忆"), QStringLiteral("3D 深度模型")};
    auto wMode = worldModes[std::clamp(c.world.mode, 0, 1)].toStdString();
    f.choice("world.mode", "世界模型模式", "世界模型", wMode, worldModes);
    if (f.changes.contains("world.mode")) c.world.mode = worldModes.indexOf(QString::fromStdString(wMode));
    f.number("world.depthFps", "深度推理帧率（FPS）", "世界模型", c.world.depthFps, 1, 60, 1);
    f.number("world.horizontalFov", "水平视场角 FOV（°）", "世界模型", c.world.horizontalFov, 10, 170, 1);
    f.number("world.lostGraceMs", "丢失宽限时间（ms）", "世界模型", c.world.lostGraceMs, 0, 2000, 10);
    f.number("world.confirmMs", "挑战者确认时间（ms）", "世界模型", c.world.confirmMs, 0, 2000, 10);
    f.number("world.cooldownMs", "切靶冷却时间（ms）", "世界模型", c.world.cooldownMs, 0, 5000, 10);
    f.number("world.scoreMargin", "切靶分数门槛", "世界模型", c.world.scoreMargin, 0, 1, .02);
    f.number("world.headBodyRatio", "头/身高度比", "世界模型", c.world.headBodyHeightRatio, .05, .7, .01);
    f.boolean("world.inferVirtual", "推算虚拟完整人形", "世界模型", c.world.inferVirtualPerson);
    f.number("world.smallTargetHeight", "小目标最小高度（px）", "世界模型", c.world.smallTargetHeight, 4, 256, 2);
    f.boolean("world.distanceAimEnabled", "启用距离分段瞄点", "世界模型 · 距离瞄点", c.world.distanceAimEnabled);
    f.number("world.distanceAimThresholdM", "近/远切换距离（米）", "世界模型 · 距离瞄点", c.world.distanceAimThresholdM, 1, 1000, 1);

    f.number("crosshair.width", "取样区域宽度（px）", "准星找色", c.crosshair_rect_w, 4, 256, 1);
    f.number("crosshair.height", "取样区域高度（px）", "准星找色", c.crosshair_rect_h, 4, 256, 1);
    f.number("crosshair.offsetY", "垂直偏移（正数向下，px）", "准星找色", c.crosshair_offset_y, -2048, 2048, 1);
    f.number("crosshair.pixels", "最小像素阈值", "准星找色", c.crosshair_min_pixel_count, 1, 200, 1);
    f.number("crosshair.close", "闭合滤波半径", "准星找色", c.crosshair_close_radius, 0, 7, 1);
    for (size_t i = 0; i < c.crosshair_colors.size(); ++i) {
        auto& p = c.crosshair_colors[i];
        const auto prefix = QString("color.%1.").arg(i);
        const auto title = QStringLiteral("颜色 %1 · %2").arg(i+1).arg(QString::fromStdString(p.name));
        f.boolean(prefix+"enabled", "启用颜色", title, p.enabled);
        f.range(prefix+"h", "色相 H", title, p.h_low, p.h_high, 0, 179, 1);
        f.range(prefix+"s", "饱和度 S", title, p.s_min, p.s_max, 0, 255, 1);
        f.range(prefix+"v", "亮度 V", title, p.v_min, p.v_max, 0, 255, 1);
    }
    f.number("laser.width", "取样区域宽度（px）", "镭射找色", c.laser_rect_w, 4, 4096, 1);
    f.number("laser.height", "取样区域高度（px）", "镭射找色", c.laser_rect_h, 4, 4096, 1);
    f.number("laser.centerX", "取样中心 X", "镭射找色", c.laser_center_x, 0, 8192, 1);
    f.number("laser.centerY", "取样中心 Y", "镭射找色", c.laser_center_y, 0, 8192, 1);
    f.number("laser.targetX", "瞄点区域中心 X", "镭射找色", c.laser_target_center_x, 0, 8192, 1);
    f.number("laser.targetY", "瞄点区域中心 Y", "镭射找色", c.laser_target_center_y, 0, 8192, 1);
    f.number("laser.targetW", "瞄点区域宽度", "镭射找色", c.laser_target_rect_w, 4, 4096, 1);
    f.number("laser.targetH", "瞄点区域高度", "镭射找色", c.laser_target_rect_h, 4, 4096, 1);
    f.number("laser.pixels", "最小像素阈值", "镭射找色", c.laser_min_pixel_count, 1, 10000, 1);
    f.number("laser.close", "闭合滤波半径", "镭射找色", c.laser_close_radius, 0, 9, 1);
    f.number("laser.elongation", "最小线条长宽比", "镭射找色", c.laser_min_elongation, 1, 30, .1);
    f.number("laser.smooth", "端点平滑强度", "镭射找色", c.laser_smooth, 0, 1, .05);
    for (size_t i = 0; i < c.laser_colors.size(); ++i) {
        auto& p = c.laser_colors[i];
        const auto prefix = QString("laserColor.%1.").arg(i);
        const auto title = QStringLiteral("镭射颜色 %1 · %2").arg(i+1).arg(QString::fromStdString(p.name));
        f.boolean(prefix+"enabled", "启用颜色", title, p.enabled);
        f.range(prefix+"h", "色相 H", title, p.h_low, p.h_high, 0, 179, 1);
        f.range(prefix+"s", "饱和度 S", title, p.s_min, p.s_max, 0, 255, 1);
        f.range(prefix+"v", "亮度 V", title, p.v_min, p.v_max, 0, 255, 1);
    }

    // ---- 会话 / 推理性能 ----
    f.boolean("session.adaptiveSize", "自适应推理尺寸（3:4 居中裁切）", "推理后端", c.adaptive_inference_size);
    f.number("session.detRes", "检测分辨率", "推理后端", c.detection_resolution, 128, 1280, 32);
    f.boolean("session.circleMask", "启用圆形遮罩", "推理后端", c.circle_mask);
    f.boolean("session.cudaGraph", "启用 CUDA Graph 加速", "推理性能", c.use_cuda_graph);
    f.boolean("session.spinWait", "启用自旋等待同步（低延迟）", "推理性能", c.use_spin_wait_sync);
    f.number("session.spinTimeout", "自旋等待超时（ms）", "推理性能", c.spin_wait_timeout_ms, 1, 500, 5);
    f.boolean("session.processBoost", "提升进程优先级", "系统调度", c.use_process_boost);
    f.boolean("session.mmcss", "启用 MMCSS 实时调度", "系统调度", c.use_mmcss);
    f.text("session.mmcssTask", "MMCSS 任务名", "系统调度", c.mmcss_task_name, 64);
    f.number("session.gpuReserveMB", "显存预留（MB）", "系统调度", c.gpuMemoryReserveMB, 0, 32768, 256);
    f.boolean("session.gpuExclusive", "GPU 独占调度模式", "系统调度", c.enableGpuExclusiveMode);
    f.number("session.cpuReserve", "预留 CPU 核心数", "系统调度", c.cpuCoreReserveCount, 0, 64, 1);
    f.number("session.memReserveMB", "预留系统内存（MB）", "系统调度", c.systemMemoryReserveMB, 0, 65536, 256);

    // ---- 画面采集 ----
    const QStringList capSources{"device", "udp", "tcp", "ndi", "l2", "dxgi", "wgc", "win32"};
    const QStringList capSourceLabels{QStringLiteral("采集卡 / 视频设备"), QStringLiteral("UDP 推流"),
        QStringLiteral("TCP 推流"), QStringLiteral("NDI 低延迟接收"), QStringLiteral("L2 直连"),
        QStringLiteral("DXGI 桌面采集"), QStringLiteral("WGC 窗口采集"), QStringLiteral("Win32 截屏")};
    f.choice("captureSrc.source", "采集来源", "采集来源", c.capture_source, capSources, capSourceLabels);
    const QStringList devApis{"mf", "dshow", "hws"};
    const QStringList devApiLabels{QStringLiteral("Media Foundation"), QStringLiteral("DirectShow"), QStringLiteral("HWS 采集卡 SDK")};
    f.choice("captureSrc.deviceApi", "采集卡接口", "采集来源", c.capture_device_api, devApis, devApiLabels);
    f.text("captureSrc.device", "采集设备名", "采集来源", c.capture_device, 128);
    f.text("captureSrc.streamUrl", "流地址（UDP/TCP）", "采集来源", c.capture_stream_url, 256);
    f.text("captureSrc.ndiSource", "NDI 源名称", "采集来源", c.capture_ndi_source, 128);
    f.text("captureSrc.dxgiOutput", "DXGI 显示器（留空主屏）", "采集来源", c.capture_dxgi_output, 128);
    f.text("captureSrc.wgcTarget", "WGC 目标窗口", "采集来源", c.capture_wgc_target, 128);
    f.text("captureSrc.format", "像素格式（留空自动）", "采集参数", c.capture_format, 32);
    f.number("captureSrc.width", "采集宽度（0 自动）", "采集参数", c.capture_width, 0, 7680, 1);
    f.number("captureSrc.height", "采集高度（0 自动）", "采集参数", c.capture_height, 0, 4320, 1);
    f.number("captureSrc.fps", "采集帧率（0 自动）", "采集参数", c.capture_fps, 0, 1000, 1);
    f.boolean("captureSrc.gpuDecode", "启用 GPU 硬件解码", "采集参数", c.capture_gpu_decode);
    f.boolean("captureSrc.nv12Direct", "NV12 零拷贝直通", "采集参数", c.capture_nv12_direct);
    f.boolean("captureSrc.crosshairOverlap", "准星找色与推理并行", "采集参数", c.crosshair_inference_overlap);

    // ---- 硬件 ----
    const QStringList inputMethods{"MAKCU", "MAKCUNEW", "KMBOXNET", "FERRUM", "CPBOX", "PNA", "DHZBOX", "CAT", "JANUS", "OLIVERBOX", "WIN32"};
    f.choice("hw.method", "主控制设备", "主硬件", c.input_method, inputMethods);
    f.text("hw.makcuPort", "MAKCU 串口", "MAKCU / Ferrum / CPBox / P&A", c.makcu_port, 64);
    f.number("hw.makcuBaud", "MAKCU 波特率", "MAKCU / Ferrum / CPBox / P&A", c.makcu_baudrate, 9600, 12000000, 115200);
    f.text("hw.makcuNewPort", "MAKCUNEW 鼠标串口", "MAKCU / Ferrum / CPBox / P&A", c.makcu_new_port, 64);
    f.number("hw.makcuNewBaud", "MAKCUNEW 鼠标波特率", "MAKCU / Ferrum / CPBox / P&A", c.makcu_new_baudrate, 9600, 12000000, 115200);
    f.text("hw.makcuNewKbdPort", "MAKCUNEW 键盘串口（双盒）", "MAKCU / Ferrum / CPBox / P&A", c.makcu_new_port_kbd, 64);
    f.text("hw.ferrumPort", "Ferrum 串口", "MAKCU / Ferrum / CPBox / P&A", c.ferrum_port, 64);
    f.text("hw.cpboxPort", "CPBox 串口", "MAKCU / Ferrum / CPBox / P&A", c.cpbox_port, 64);
    f.text("hw.pnaPort", "P&A PRO 串口", "MAKCU / Ferrum / CPBox / P&A", c.pna_port, 64);
    f.number("hw.pnaBaud", "P&A PRO 波特率", "MAKCU / Ferrum / CPBox / P&A", c.pna_baudrate, 115200, 8000000, 115200);
    f.text("hw.kmboxIp", "KMBox Net IP", "网络盒子", c.kmbox_net_ip, 64);
    f.text("hw.kmboxPort", "KMBox Net 端口", "网络盒子", c.kmbox_net_port, 16);
    f.text("hw.kmboxUuid", "KMBox Net UUID", "网络盒子", c.kmbox_net_uuid, 64);
    f.text("hw.dhzIp", "DHZBox IP", "网络盒子", c.dhzbox_ip, 64);
    f.number("hw.dhzPort", "DHZBox 端口", "网络盒子", c.dhzbox_port, 1, 65535, 1);
    f.text("hw.catIp", "CAT 盒子 IP", "网络盒子", c.cat_ip, 64);
    f.number("hw.catPort", "CAT 盒子端口", "网络盒子", c.cat_port, 1, 65535, 1);
    f.text("hw.catUuid", "CAT UUID", "网络盒子", c.cat_uuid, 64);
    f.boolean("hw.janusAutoReconnect", "Janus 断线自动重连", "副盒与重连", c.janus_auto_reconnect);
    f.boolean("hw.secondaryEnabled", "启用副盒（键盘/副控）", "副盒与重连", c.secondary_box.enabled);
    f.choice("hw.secondaryMethod", "副盒类型", "副盒与重连", c.secondary_box.method, inputMethods);
    f.text("hw.secondaryPort", "副盒串口", "副盒与重连", c.secondary_box.port, 64);
    f.text("hw.secondaryIp", "副盒 IP", "副盒与重连", c.secondary_box.ip, 64);
    f.number("hw.secondaryUdpPort", "副盒 UDP 端口", "副盒与重连", c.secondary_box.udp_port, 1, 65535, 1);

    // ---- AI 模型 ----
    QStringList modelFiles;
    QDir modelDir(QStringLiteral("models"));
    if (modelDir.exists()) {
        for (const auto& fi : modelDir.entryInfoList(QStringList{"*.engine", "*.onnx", "*.apom"}, QDir::Files, QDir::Name)) {
            modelFiles.append(fi.fileName());
        }
    }
    if (!modelFiles.contains(QString::fromStdString(c.ai_model))) {
        modelFiles.prepend(QString::fromStdString(c.ai_model));
    }
    f.choice("model.file", "当前 AI 模型（切换后重启推理生效）", "AI 模型", c.ai_model, modelFiles);
    const QStringList precisions{"fp16", "int8"};
    const QStringList precLabels{QStringLiteral("FP16（默认推荐）"), QStringLiteral("INT8（需校准图集）")};
    f.choice("model.precision", "TensorRT 导出精度", "AI 模型", c.engine_precision, precisions, precLabels);
    f.boolean("model.fixedInput", "固定模型输入尺寸", "AI 模型", c.fixed_input_size);
    f.text("model.int8Dir", "INT8 校准图目录", "AI 模型", c.int8_calib_dir, 256);
    f.number("model.int8Images", "INT8 校准张数", "AI 模型", c.int8_calib_images, 1, 2000, 10);

    // ---- Janus 设备控制 ----
    const QStringList jTransports{"serial", "udp"};
    const QStringList jTransLabels{QStringLiteral("串口（USB-CDC）"), QStringLiteral("UDP 网络")};
    f.choice("janus.transport", "连接方式", "Janus 连接", c.janus_transport, jTransports, jTransLabels);
    f.text("janus.port", "Janus 串口", "Janus 连接", c.janus_port, 64);
    f.number("janus.baud", "Janus 波特率", "Janus 连接", c.janus_baudrate, 115200, 12000000, 115200);
    f.text("janus.ip", "Janus IP 地址", "Janus 连接", c.janus_ip, 64);
    f.number("janus.ipPort", "Janus UDP 端口", "Janus 连接", c.janus_ip_port, 1, 65535, 1);
    const QStringList jModes{QStringLiteral("性能模式（8K 合并）"), QStringLiteral("透传模式（描述符保真）")};
    auto jMode = jModes[std::clamp(c.janus_mode, 0, 1)].toStdString();
    f.choice("janus.mode", "工作模式（仅游戏外切换）", "Janus 板端参数", jMode, jModes);
    if (f.changes.contains("janus.mode")) c.janus_mode = jModes.indexOf(QString::fromStdString(jMode));
    const QStringList jPassModes{QStringLiteral("键鼠都透传"), QStringLiteral("只透传键盘"), QStringLiteral("只透传鼠标"), QStringLiteral("都不透传")};
    auto jPass = jPassModes[std::clamp(c.janus_pass_mode, 0, 3)].toStdString();
    f.choice("janus.passMode", "透传策略", "Janus 板端参数", jPass, jPassModes);
    if (f.changes.contains("janus.passMode")) c.janus_pass_mode = jPassModes.indexOf(QString::fromStdString(jPass));
    const QStringList jRates{QStringLiteral("1K Hz"), QStringLiteral("2K Hz"), QStringLiteral("4K Hz"), QStringLiteral("8K Hz")};
    auto jRate = jRates[std::clamp(c.janus_rate, 0, 3)].toStdString();
    f.choice("janus.rate", "回报率", "Janus 板端参数", jRate, jRates);
    if (f.changes.contains("janus.rate")) c.janus_rate = jRates.indexOf(QString::fromStdString(jRate));
    bool jSmooth = c.janus_smooth != 0;
    f.boolean("janus.smooth", "开启板端轨迹细分", "Janus 板端参数", jSmooth);
    if (f.changes.contains("janus.smooth")) c.janus_smooth = jSmooth ? 1 : 0;
    f.number("janus.smoothSteps", "细分步数", "Janus 板端参数", c.janus_smooth_steps, 1, 16, 1);
    f.number("janus.smoothMaxStep", "单周期单轴最大步长", "Janus 板端参数", c.janus_smooth_maxstep, 1, 64, 1);
    bool jClone = c.janus_identity_clone != 0;
    f.boolean("janus.identityClone", "克隆实体键鼠描述符", "Janus 板端参数", jClone);
    if (f.changes.contains("janus.identityClone")) c.janus_identity_clone = jClone ? 1 : 0;
    f.number("janus.injectTimeout", "断连注入保护超时（ms，0 关）", "Janus 板端参数", c.janus_inject_timeout_ms, 0, 10000, 50);
    f.number("janus.kbdHoldMs", "键盘卡键保护（ms，0 关）", "Janus 板端参数", c.janus_kbd_hold_ms, 0, 30000, 100);
    bool jApplyConn = c.janus_apply_on_connect != 0;
    f.boolean("janus.applyOnConnect", "连接板子时自动下发参数", "Janus 板端参数", jApplyConn);
    if (f.changes.contains("janus.applyOnConnect")) c.janus_apply_on_connect = jApplyConn ? 1 : 0;
    f.boolean("janus.pauseAimSwapped", "切手柄模式时暂停自瞄", "Janus 板端参数", c.janus_pause_aim_when_swapped);

    // ---- 自动采集扩展 ----
    const QStringList capFmts{"jpg", "png"};
    f.choice("capture.format", "保存图片格式", "自动采集", c.auto_capture_format, capFmts);
    f.number("capture.quality", "JPG 压缩质量", "自动采集", c.auto_capture_quality, 50, 100, 1);
    f.boolean("capture.onDetection", "检测到目标时触发采集", "自动采集", c.auto_capture_on_detection);
    f.boolean("capture.anyDetection", "任意目标（不限瞄准类别）", "自动采集", c.auto_capture_any_detection);
    f.boolean("capture.forceAll", "勾选全部强制键时需同时按住", "自动采集", c.auto_capture_force_all);
    f.text("capture.outputDir", "输出目录", "自动采集", c.auto_capture_output_dir, 256);
    f.boolean("capture.profileSubdir", "按配置文件分子目录", "自动采集", c.auto_capture_profile_subdir);
    f.boolean("capture.dateSubdir", "按日期分子目录", "自动采集", c.auto_capture_date_subdir);

    // ---- 宏与 Lua 扩展 ----
    f.choice("macro.stopKey", "宏紧急停止键", "宏编排", c.macro_stop_key, allKeys);
    f.boolean("macro.primaryBtn", "转发主按键事件到宏", "宏编排", c.macro_primary_button_events);
    f.choice("lua.stopKey", "Lua 紧急停止键", "Lua 脚本", c.lua_stop_key, allKeys);
    QStringList luaIds{QString()}, luaLabels{QStringLiteral("未选择")};
    for (const auto& s : c.lua_scripts) {
        luaIds.append(QString::fromStdString(s.id));
        luaLabels.append(QString::fromStdString(s.name.empty() ? s.id : s.name));
    }
    if (!luaIds.contains(QString::fromStdString(c.lua_active_script))) {
        luaIds.append(QString::fromStdString(c.lua_active_script));
        luaLabels.append(QString::fromStdString(c.lua_active_script));
    }
    f.choice("lua.activeScript", "当前激活的 Lua 脚本", "Lua 脚本", c.lua_active_script, luaIds, luaLabels);

    // ---- 调试与回放 ----
    f.boolean("debug.verbose", "输出详细调试日志", "调试与回放", c.verbose);
    f.boolean("debug.replayEnabled", "启用回放录制", "调试与回放", c.replay_record_enabled);
    f.number("debug.replaySeconds", "回放缓冲时长（秒）", "调试与回放", c.replay_seconds, 1, 120, 1);
    f.number("debug.replaySpeed", "回放倍速", "调试与回放", c.replay_playback_speed, .1, 2.0, .05);
    f.number("debug.screenshotDelay", "手动截图冷却（ms）", "调试与回放", c.screenshot_delay, 50, 5000, 50);
}

QJsonObject snapshot(Config& c) {
    Fields global;
    globalFields(global, c);
    QJsonArray scopes;
    scopes.append(QJsonObject{{"id", "global"}, {"name", "识别与找色"},
        {"group", "全局"}, {"note", "调整全局识别阈值、准星与镭射取样区域和已有颜色范围。"}, {"fields", global.schema}});
    for (size_t i = 0; i < c.hotkeys.size(); ++i) {
        auto& h = c.hotkeys[i];
        Fields fields;
        hotkeyFields(fields, h);
        aimSourceFields(fields, c, int(i));
        QStringList keys;
        for (const auto& k : h.keys) keys.append(QString::fromStdString(k));
        scopes.append(QJsonObject{{"id", QString("hotkey:%1").arg(i)},
            {"index", int(i)},
            {"name", QString::fromStdString(h.name)}, {"group", QString::fromStdString(h.group)},
            {"aimSource", int(aimSourceOf(h))}, {"hotkeyEnabled", h.enabled},
            {"keys", QJsonArray::fromStringList(keys)},
            {"assignedKeys", int(h.keys.size())}, {"chord", h.keys_chord},
            {"aimClassCount", int(h.aim_classes.size())},
            {"triggerClassCount", int(h.trigger_classes.size())},
            {"note", QStringLiteral("触发键：%1。编辑某套参数不会自动切换游戏中正在使用的参数档。类别瞄点优先于默认瞄点；上下限相同时固定瞄点。").arg(keys.join(" + "))},
            {"fields", fields.schema}});
    }
    QJsonObject result{{"profile", QFileInfo(QString::fromStdString(c.configPath())).completeBaseName()},
        {"activeGroup", QString::fromStdString(c.active_hotkey_group)}, {"scopes", scopes}};
    const QByteArray hashInput = QByteArray::fromStdString(c.configPath()) + '\0' +
        QJsonDocument(result).toJson(QJsonDocument::Compact);
    result.insert("revision", QString::fromLatin1(QCryptographicHash::hash(hashInput, QCryptographicHash::Sha256).toHex()));

    // Non-revision metadata for rich desktop-parity UI controls.
    result.insert("availableKeys", QJsonArray::fromStringList(allKeyIds()));
    QJsonArray luaArr;
    for (const auto& s : c.lua_scripts) {
        luaArr.append(QJsonObject{{"id", QString::fromStdString(s.id)},
                                  {"name", QString::fromStdString(s.name)},
                                  {"source", QString::fromStdString(s.source)}});
    }
    result.insert("luaScripts", luaArr);
    QJsonArray classList;
    for (const auto& cf : c.class_filters) {
        classList.append(QJsonObject{{"id", cf.class_id}, {"name", QString::fromStdString(cf.class_name)},
                                     {"bucket", int(cf.bucket)}});
    }
    result.insert("classes", classList);
    QJsonArray profArr;
    for (const auto& name : ConfigProfiles::instance().names()) profArr.append(name);
    result.insert("profiles", profArr);
    result.insert("activeProfile", ConfigProfiles::instance().activeName());

    // Expose active ballistic plan's 4-segment summary per hotkey for LAN segmented tuner.
    QJsonObject ballisticMeta;
    for (size_t i = 0; i < c.hotkeys.size(); ++i) {
        const auto& hk = c.hotkeys[i];
        std::vector<BallisticStep> steps;
        QString planName;
        if (const auto* prof = bloody_library::find(c, hk.ballistic_plan)) {
            steps = prof->steps;
            planName = QString::fromStdString(prof->name);
        }
        const auto segs = runtime::ballistics::summarizeToSegments(steps, 20);
        QJsonArray segArr;
        for (const auto& s : segs) {
            segArr.append(QJsonObject{{"durationMs", s.durationMs}, {"dx", s.dxPerStep}, {"dy", s.dyPerStep}});
        }
        ballisticMeta.insert(QString("hotkey:%1").arg(i), QJsonObject{
            {"planId", QString::fromStdString(hk.ballistic_plan)},
            {"planName", planName},
            {"stepCount", int(steps.size())},
            {"ffX", QJsonArray{hk.recovered_pid.motionPixelsPerCountX,
                               hk.recovered_secondary_pid.motionPixelsPerCountX,
                               hk.recovered_scope_pid.motionPixelsPerCountX}},
            {"ffY", QJsonArray{hk.recovered_pid.motionPixelsPerCountY,
                               hk.recovered_secondary_pid.motionPixelsPerCountY,
                               hk.recovered_scope_pid.motionPixelsPerCountY}},
            {"segments", segArr}
        });
    }
    result.insert("ballisticMeta", ballisticMeta);
    return result;
}
QByteArray jsonError(const QString& error) {
    return QJsonDocument(QJsonObject{{"error", error}}).toJson(QJsonDocument::Compact);
}
}

LanTuningServer::LanTuningServer(QObject* parent) : QObject(parent), server_(new QTcpServer(this)) {
    connect(server_, &QTcpServer::newConnection, this, &LanTuningServer::acceptConnections);
    server_->setMaxPendingConnections(16);
}
LanTuningServer::~LanTuningServer() { stop(); }
bool LanTuningServer::running() const { return server_->isListening(); }
bool LanTuningServer::start(quint16 port, QString& error) {
    stop();
    if (port < 1024 || !server_->listen(QHostAddress::AnyIPv4, port)) {
        error = port < 1024 ? QStringLiteral("端口必须在 1024～65535 之间") : server_->errorString();
        return false;
    }
    for (int i = 0; i < 4; ++i)
        token_ += QByteArray::number(QRandomGenerator::system()->generate64(), 16).rightJustified(16, '0');
    lastWrite_.invalidate();
    emit activity(QStringLiteral("已开启，等待浏览器连接"));
    return true;
}
void LanTuningServer::stop() {
    server_->close();
    const auto sockets = sockets_;
    for (auto* s : sockets) s->abort();
    token_.clear();
}
QStringList LanTuningServer::urls() const {
    QStringList result;
    if (!running()) return result;
    for (const auto& nic : QNetworkInterface::allInterfaces()) {
        if (!nic.flags().testFlag(QNetworkInterface::IsUp) ||
            !nic.flags().testFlag(QNetworkInterface::IsRunning) ||
            nic.flags().testFlag(QNetworkInterface::IsLoopBack)) continue;
        for (const auto& entry : nic.addressEntries()) {
            const auto ip = entry.ip();
            if (ip.protocol() != QAbstractSocket::IPv4Protocol || ip.isLoopback() ||
                ip.toString().startsWith("169.254.")) continue;
            result.append(QString("http://%1:%2/#%3").arg(ip.toString()).arg(server_->serverPort()).arg(QString::fromLatin1(token_)));
        }
    }
    result.removeDuplicates();
    result.append(QString("http://127.0.0.1:%1/#%2").arg(server_->serverPort()).arg(QString::fromLatin1(token_)));
    return result;
}
void LanTuningServer::acceptConnections() {
    while (server_->hasPendingConnections()) {
        auto* s = server_->nextPendingConnection();
        if (sockets_.size() >= 24) { s->abort(); s->deleteLater(); continue; }
        sockets_.insert(s);
        s->setReadBufferSize(300 * 1024);
        connect(s, &QTcpSocket::readyRead, this, [this, s] { readRequest(s); });
        connect(s, &QTcpSocket::disconnected, this, [this, s] {
            sockets_.remove(s); s->deleteLater();
        });
        QTimer::singleShot(8000, s, [s] { s->abort(); });
        if (s->bytesAvailable()) readRequest(s);
    }
}
void LanTuningServer::reply(QTcpSocket* s, int status, const QByteArray& body, const QByteArray& type) {
    if (s->property("responded").toBool()) return;
    s->setProperty("responded", true);
    const QByteArray reason = status == 200 ? "OK" : "Request Failed";
    s->write("HTTP/1.1 " + QByteArray::number(status) + " " + reason + "\r\nContent-Type: " + type +
        "\r\nContent-Length: " + QByteArray::number(body.size()) +
        "\r\nConnection: close\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff"
        "\r\nReferrer-Policy: no-referrer\r\nX-Frame-Options: DENY"
        "\r\nContent-Security-Policy: default-src 'self'; script-src 'self'; style-src 'self'; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'\r\n\r\n" + body);
    s->disconnectFromHost();
}
void LanTuningServer::readRequest(QTcpSocket* s) {
    if (s->property("responded").toBool()) return;
    QByteArray data = s->property("request").toByteArray() + s->readAll();
    if (data.size() > 272*1024) { reply(s, 413, jsonError("请求过大")); return; }
    s->setProperty("request", data);
    const auto end = data.indexOf("\r\n\r\n");
    if (end < 0) {
        if (data.size() > 8192) reply(s, 431, jsonError("请求头过大"));
        return;
    }
    if (end > 8192) { reply(s, 431, jsonError("请求头过大")); return; }
    const auto lines = data.left(end).split('\n');
    const auto first = lines.front().trimmed().split(' ');
    if (first.size() != 3 || first[2] != "HTTP/1.1") { reply(s, 400, jsonError("无效请求")); return; }
    QMap<QByteArray, QByteArray> headers;
    for (int i = 1; i < lines.size(); ++i) {
        const auto colon = lines[i].indexOf(':');
        const auto name = lines[i].left(colon).trimmed().toLower();
        if (colon <= 0 || headers.contains(name)) { reply(s, 400, jsonError("无效请求头")); return; }
        headers.insert(name, lines[i].mid(colon+1).trimmed());
    }
    if (!headers.contains("host") || headers.contains("transfer-encoding")) {
        reply(s, 400, jsonError("不支持的请求格式")); return;
    }
    bool lengthOk = true;
    const qlonglong length = headers.contains("content-length") ? headers["content-length"].toLongLong(&lengthOk) : 0;
    if (!lengthOk || length < 0 || length > 256*1024) { reply(s, 413, jsonError("请求长度无效")); return; }
    if (data.size() < end+4+length) return;
    if (data.size() != end+4+length) { reply(s, 400, jsonError("不支持批量请求")); return; }
    const auto method = first[0], path = first[1];
    if (method == "GET" && (path == "/" || path == "/index.html" || path == "/app.js" || path == "/style.css")) {
        QFile file(":/lan" + QString::fromLatin1(path == "/" ? QByteArray("/index.html") : path));
        if (!file.open(QIODevice::ReadOnly)) { reply(s, 500, jsonError("网页资源不可用")); return; }
        reply(s, 200, file.readAll(), path.endsWith(".js") ? "text/javascript; charset=utf-8" :
              path.endsWith(".css") ? "text/css; charset=utf-8" : "text/html; charset=utf-8");
        return;
    }
    if (headers.value("authorization") != "Bearer " + token_ || token_.isEmpty()) {
        reply(s, 401, jsonError("访问凭据无效，请从本机重新复制完整地址")); return;
    }
    if (headers.contains("origin") && headers.value("origin") != "http://" + headers.value("host")) {
        reply(s, 403, jsonError("不允许跨站请求")); return;
    }
    if (method == "GET" && path == "/api/state") {
        reply(s, 200, QJsonDocument(state()).toJson(QJsonDocument::Compact)); return;
    }
    if (method == "GET" && path == "/api/live") {
        reply(s, 200, QJsonDocument(liveStatus()).toJson(QJsonDocument::Compact)); return;
    }
    if (method == "GET" && path == "/api/logs") {
        const auto linesSnap = AppLog::Snapshot();
        QJsonArray arr;
        const size_t startIdx = linesSnap.size() > 300 ? linesSnap.size() - 300 : 0;
        for (size_t i = startIdx; i < linesSnap.size(); ++i) arr.append(QString::fromStdString(linesSnap[i]));
        reply(s, 200, QJsonDocument(QJsonObject{{"lines", arr}, {"total", int(linesSnap.size())}}).toJson(QJsonDocument::Compact));
        return;
    }
    if (method == "POST" && (path == "/api/apply" || path == "/api/action")) {
        if (headers.value("content-type").split(';').front().trimmed() != "application/json") {
            reply(s, 415, jsonError("需要 JSON 请求")); return;
        }
        QJsonParseError error;
        const auto doc = QJsonDocument::fromJson(data.mid(end+4, length), &error);
        if (error.error != QJsonParseError::NoError || !doc.isObject()) {
            reply(s, 400, jsonError("JSON 格式错误")); return;
        }
        if (path == "/api/apply") apply(s, doc.object());
        else handleAction(s, doc.object());
        return;
    }
    reply(s, 404, jsonError("地址不存在"));
}
QJsonObject LanTuningServer::state() {
    std::lock_guard<std::recursive_mutex> lock(configMutex);
    auto obj = snapshot(config);
    obj.insert("live", liveStatus());
    return obj;
}
QJsonObject LanTuningServer::liveStatus() {
    QJsonObject live;
    live.insert("inferenceRunning", g_inference_session && g_inference_session->running());
    {
        std::lock_guard<std::recursive_mutex> lock(configMutex);
        live.insert("model", QString::fromStdString(config.ai_model));
        live.insert("backend", QString::fromStdString(config.backend));
        live.insert("inputMethod", QString::fromStdString(config.input_method));
        live.insert("captureSource", QString::fromStdString(config.capture_source));
        live.insert("activeGroup", QString::fromStdString(config.active_hotkey_group));
        live.insert("hotkeyCount", int(config.hotkeys.size()));
        live.insert("worldEnabled", config.world.enabled);
        live.insert("recoilEnabled", config.recoil_global_enabled);
        live.insert("flashEnabled", config.auto_flash_enabled);
        live.insert("captureEnabled", config.auto_capture_enabled);
    }
    live.insert("activeProfile", ConfigProfiles::instance().activeName());
    return live;
}
void LanTuningServer::handleAction(QTcpSocket* s, const QJsonObject& req) {
    if (lastWrite_.isValid() && lastWrite_.elapsed() < 150) {
        reply(s, 429, jsonError("操作过快，请稍后重试")); return;
    }
    lastWrite_.start();
    const QString action = req.value("action").toString();
    if (action == "logs.clear") {
        AppLog::Clear();
        reply(s, 200, QJsonDocument(QJsonObject{{"ok", true}}).toJson(QJsonDocument::Compact));
        return;
    }
    if (action == "profile.switch") {
        QString err;
        if (!ConfigProfiles::instance().switchTo(req.value("name").toString(), &err)) {
            reply(s, 400, jsonError(err.isEmpty() ? QStringLiteral("切换配置失败") : err)); return;
        }
        emit activity(QStringLiteral("%1 切换了配置文件").arg(s->peerAddress().toString()));
        reply(s, 200, QJsonDocument(state()).toJson(QJsonDocument::Compact));
        return;
    }
    if (action == "profile.saveAs") {
        QString err;
        if (!ConfigProfiles::instance().saveAs(req.value("name").toString(), true, &err)) {
            reply(s, 400, jsonError(err.isEmpty() ? QStringLiteral("另存配置失败") : err)); return;
        }
        emit activity(QStringLiteral("%1 另存了配置文件").arg(s->peerAddress().toString()));
        reply(s, 200, QJsonDocument(state()).toJson(QJsonDocument::Compact));
        return;
    }
    if (action == "profile.delete") {
        QString err;
        if (!ConfigProfiles::instance().remove(req.value("name").toString(), &err)) {
            reply(s, 400, jsonError(err.isEmpty() ? QStringLiteral("删除配置失败") : err)); return;
        }
        emit activity(QStringLiteral("%1 删除了配置文件").arg(s->peerAddress().toString()));
        reply(s, 200, QJsonDocument(state()).toJson(QJsonDocument::Compact));
        return;
    }

    bool mutated = false;
    QString errMsg;
    {
        std::lock_guard<std::recursive_mutex> lock(configMutex);
        Config candidate = config;
        if (action == "hotkey.add") {
            HotkeyProfile hk;
            const auto name = req.value("name").toString().trimmed();
            const auto grp = req.value("group").toString().trimmed();
            hk.name = name.isEmpty() ? ("Aim " + std::to_string(candidate.hotkeys.size() + 1)) : name.toStdString();
            hk.group = grp.isEmpty() ? (candidate.active_hotkey_group.empty() ? std::string(u8"默认") : candidate.active_hotkey_group) : grp.toStdString();
            candidate.hotkeys.push_back(std::move(hk));
            mutated = true;
        } else if (action == "hotkey.duplicate") {
            const int idx = req.value("index").toInt(-1);
            if (idx < 0 || idx >= int(candidate.hotkeys.size())) errMsg = QStringLiteral("热键不存在");
            else {
                auto copy = candidate.hotkeys[idx];
                copy.name += " (副本)";
                candidate.hotkeys.insert(candidate.hotkeys.begin() + idx + 1, std::move(copy));
                mutated = true;
            }
        } else if (action == "hotkey.delete") {
            const int idx = req.value("index").toInt(-1);
            if (idx < 0 || idx >= int(candidate.hotkeys.size())) errMsg = QStringLiteral("热键不存在");
            else if (candidate.hotkeys.size() <= 1) errMsg = QStringLiteral("至少需要保留一个热键配置");
            else {
                candidate.hotkeys.erase(candidate.hotkeys.begin() + idx);
                mutated = true;
            }
        } else if (action == "hotkey.setKeys") {
            const int idx = req.value("index").toInt(-1);
            if (idx < 0 || idx >= int(candidate.hotkeys.size())) errMsg = QStringLiteral("热键不存在");
            else {
                const auto validKeys = allKeyIds();
                std::vector<std::string> nextKeys;
                for (const auto& v : req.value("keys").toArray()) {
                    const auto k = v.toString();
                    if (!k.isEmpty() && validKeys.contains(k) &&
                        std::find(nextKeys.begin(), nextKeys.end(), k.toStdString()) == nextKeys.end()) {
                        nextKeys.push_back(k.toStdString());
                    }
                }
                candidate.hotkeys[idx].keys = std::move(nextKeys);
                if (req.contains("chord") && req.value("chord").isBool())
                    candidate.hotkeys[idx].keys_chord = req.value("chord").toBool();
                mutated = true;
            }
        } else if (action == "aimClass.add") {
            const int idx = req.value("hotkeyIndex").toInt(-1);
            const int cid = req.value("classId").toInt(-1);
            if (idx < 0 || idx >= int(candidate.hotkeys.size()) || cid < 0 || cid > 255) errMsg = QStringLiteral("无效的热键或类别 ID");
            else {
                auto& list = candidate.hotkeys[idx].aim_classes;
                const bool exists = std::any_of(list.begin(), list.end(), [&](const HotkeyAimClass& a) { return a.class_id == cid; });
                if (exists) errMsg = QStringLiteral("该类别已在瞄准列表中");
                else {
                    HotkeyAimClass a; a.class_id = cid;
                    list.push_back(std::move(a));
                    mutated = true;
                }
            }
        } else if (action == "aimClass.delete") {
            const int idx = req.value("hotkeyIndex").toInt(-1);
            const int ci = req.value("classIndex").toInt(-1);
            if (idx < 0 || idx >= int(candidate.hotkeys.size()) || ci < 0 || ci >= int(candidate.hotkeys[idx].aim_classes.size()))
                errMsg = QStringLiteral("类别项不存在");
            else {
                candidate.hotkeys[idx].aim_classes.erase(candidate.hotkeys[idx].aim_classes.begin() + ci);
                mutated = true;
            }
        } else if (action == "aimClass.move") {
            const int idx = req.value("hotkeyIndex").toInt(-1);
            const int ci = req.value("classIndex").toInt(-1);
            const int delta = req.value("delta").toInt(0);
            if (idx < 0 || idx >= int(candidate.hotkeys.size())) errMsg = QStringLiteral("热键不存在");
            else {
                auto& list = candidate.hotkeys[idx].aim_classes;
                const int target = ci + delta;
                if (ci >= 0 && ci < int(list.size()) && target >= 0 && target < int(list.size())) {
                    std::swap(list[ci], list[target]);
                    mutated = true;
                } else errMsg = QStringLiteral("无法移动");
            }
        } else if (action == "triggerClass.add") {
            const int idx = req.value("hotkeyIndex").toInt(-1);
            const int cid = req.value("classId").toInt(-1);
            if (idx < 0 || idx >= int(candidate.hotkeys.size()) || cid < 0 || cid > 255) errMsg = QStringLiteral("无效的热键或类别 ID");
            else {
                auto& list = candidate.hotkeys[idx].trigger_classes;
                const bool exists = std::any_of(list.begin(), list.end(), [&](const TriggerAimClass& a) { return a.class_id == cid; });
                if (exists) errMsg = QStringLiteral("该类别已在扳机列表中");
                else {
                    TriggerAimClass tc; tc.class_id = cid;
                    list.push_back(tc);
                    mutated = true;
                }
            }
        } else if (action == "triggerClass.delete") {
            const int idx = req.value("hotkeyIndex").toInt(-1);
            const int ci = req.value("classIndex").toInt(-1);
            if (idx < 0 || idx >= int(candidate.hotkeys.size()) || ci < 0 || ci >= int(candidate.hotkeys[idx].trigger_classes.size()))
                errMsg = QStringLiteral("扳机类别不存在");
            else {
                candidate.hotkeys[idx].trigger_classes.erase(candidate.hotkeys[idx].trigger_classes.begin() + ci);
                mutated = true;
            }
        } else if (action == "flashRule.add") {
            const int cid = req.value("classId").toInt(-1);
            if (cid < 0 || cid > 255) errMsg = QStringLiteral("无效的类别 ID");
            else {
                auto& rules = candidate.auto_flash_mode == 1 ? candidate.auto_flash_distance_rules : candidate.auto_flash_rules;
                const bool exists = std::any_of(rules.begin(), rules.end(), [&](const runtime::AutoFlashRule& r) { return r.class_id == cid; });
                if (exists) errMsg = QStringLiteral("该类别规则已存在");
                else {
                    runtime::AutoFlashRule r;
                    r.class_id = cid;
                    r.area_percent = candidate.auto_flash_mode == 1 ? candidate.auto_flash_distance_meters : candidate.auto_flash_area_percent;
                    r.confirmation_ms = candidate.auto_flash_confirmation_ms;
                    rules.push_back(r);
                    mutated = true;
                }
            }
        } else if (action == "flashRule.delete") {
            const int cid = req.value("classId").toInt(-1);
            auto& rules = candidate.auto_flash_mode == 1 ? candidate.auto_flash_distance_rules : candidate.auto_flash_rules;
            const auto oldSize = rules.size();
            rules.erase(std::remove_if(rules.begin(), rules.end(), [&](const runtime::AutoFlashRule& r) { return r.class_id == cid; }), rules.end());
            if (rules.size() == oldSize) errMsg = QStringLiteral("未找到该类别规则");
            else mutated = true;
        } else if (action == "color.add") {
            const QString target = req.value("target").toString();
            const QString name = req.value("name").toString().trimmed();
            CrosshairColorProfileConfig cp;
            cp.name = name.isEmpty() ? "Custom" : name.toStdString();
            if (target == "global") { candidate.crosshair_colors.push_back(cp); mutated = true; }
            else if (target == "laser") { candidate.laser_colors.push_back(cp); mutated = true; }
            else if (target == "hotkey") {
                const int idx = req.value("hotkeyIndex").toInt(-1);
                if (idx >= 0 && idx < int(candidate.hotkeys.size())) {
                    if (!candidate.hotkeys[idx].crosshair_profile_configured) {
                        candidate.hotkeys[idx].crosshair = static_cast<const CrosshairProfileConfig&>(candidate);
                        candidate.hotkeys[idx].crosshair_profile_configured = true;
                    }
                    candidate.hotkeys[idx].crosshair.crosshair_colors.push_back(cp);
                    mutated = true;
                } else errMsg = QStringLiteral("热键不存在");
            } else errMsg = QStringLiteral("无效的颜色目标");
        } else if (action == "color.delete") {
            const QString target = req.value("target").toString();
            const int ci = req.value("colorIndex").toInt(-1);
            auto eraseFrom = [&](std::vector<CrosshairColorProfileConfig>& vec) {
                if (ci >= 0 && ci < int(vec.size())) { vec.erase(vec.begin() + ci); mutated = true; }
                else errMsg = QStringLiteral("颜色档不存在");
            };
            if (target == "global") eraseFrom(candidate.crosshair_colors);
            else if (target == "laser") eraseFrom(candidate.laser_colors);
            else if (target == "hotkey") {
                const int idx = req.value("hotkeyIndex").toInt(-1);
                if (idx >= 0 && idx < int(candidate.hotkeys.size())) {
                    if (!candidate.hotkeys[idx].crosshair_profile_configured) {
                        candidate.hotkeys[idx].crosshair = static_cast<const CrosshairProfileConfig&>(candidate);
                        candidate.hotkeys[idx].crosshair_profile_configured = true;
                    }
                    eraseFrom(candidate.hotkeys[idx].crosshair.crosshair_colors);
                } else errMsg = QStringLiteral("热键不存在");
            } else errMsg = QStringLiteral("无效的颜色目标");
        } else if (action == "lua.save") {
            const QString id = req.value("id").toString().trimmed();
            const QString name = req.value("name").toString().trimmed();
            const QString source = req.value("source").toString();
            if (name.isEmpty()) errMsg = QStringLiteral("脚本名称不能为空");
            else {
                const std::string sid = id.isEmpty() ? ("lua_" + std::to_string(QRandomGenerator::system()->generate64())) : id.toStdString();
                auto it = std::find_if(candidate.lua_scripts.begin(), candidate.lua_scripts.end(),
                                       [&](const lua_scripts::ScriptEntry& e) { return e.id == sid; });
                if (it != candidate.lua_scripts.end()) {
                    it->name = name.toStdString();
                    it->source = source.toStdString();
                } else {
                    candidate.lua_scripts.push_back({sid, name.toStdString(), source.toStdString()});
                }
                if (req.value("activate").toBool()) candidate.lua_active_script = sid;
                mutated = true;
            }
        } else if (action == "lua.delete") {
            const std::string sid = req.value("id").toString().toStdString();
            const auto oldSize = candidate.lua_scripts.size();
            candidate.lua_scripts.erase(std::remove_if(candidate.lua_scripts.begin(), candidate.lua_scripts.end(),
                                                       [&](const lua_scripts::ScriptEntry& e) { return e.id == sid; }),
                                        candidate.lua_scripts.end());
            if (candidate.lua_active_script == sid) candidate.lua_active_script.clear();
            if (candidate.lua_scripts.size() == oldSize) errMsg = QStringLiteral("脚本不存在");
            else mutated = true;
        } else if (action == "ballistic.saveSegments") {
            const int hkIdx = req.value("hotkeyIndex").toInt(-1);
            const QString name = req.value("name").toString().trimmed();
            const int stepMs = std::clamp(req.value("stepMs").toInt(8), 1, 100);
            const double scale = std::clamp(req.value("scale").toDouble(1.0), 0.1, 5.0);
            std::vector<runtime::ballistics::QuickSegment> segs;
            for (const auto& v : req.value("segments").toArray()) {
                const auto o = v.toObject();
                segs.push_back({std::clamp(o.value("durationMs").toInt(500), 0, 10000),
                                std::clamp(o.value("dx").toDouble(0.0), -30.0, 30.0),
                                std::clamp(o.value("dy").toDouble(2.0), -30.0, 60.0)});
            }
            auto steps = runtime::ballistics::buildSegmentedSteps(segs, stepMs, scale);
            if (steps.empty()) {
                errMsg = QStringLiteral("请至少设置一段有效下压位移");
            } else {
                const bool overwrite = req.value("overwrite").toBool(false);
                std::string targetId;
                if (overwrite && hkIdx >= 0 && hkIdx < int(candidate.hotkeys.size())) {
                    const size_t customIdx = bloody_library::customId(candidate.hotkeys[hkIdx].ballistic_plan);
                    if (customIdx > 0 && customIdx <= candidate.aimpoint_recoil_profiles.size()) {
                        auto& prof = candidate.aimpoint_recoil_profiles[customIdx - 1];
                        if (!name.isEmpty()) prof.name = name.toStdString();
                        prof.steps = std::move(steps);
                        targetId = candidate.hotkeys[hkIdx].ballistic_plan;
                    }
                }
                if (targetId.empty()) {
                    AimpointRecoilProfile prof;
                    prof.name = name.isEmpty() ? std::string("分段弹道") : name.toStdString();
                    prof.steps = std::move(steps);
                    candidate.aimpoint_recoil_profiles.push_back(std::move(prof));
                    targetId = "c:" + std::to_string(candidate.aimpoint_recoil_profiles.size());
                }
                if (hkIdx >= 0 && hkIdx < int(candidate.hotkeys.size())) {
                    candidate.hotkeys[hkIdx].ballistic_plan = targetId;
                }
                mutated = true;
            }
        } else {
            errMsg = QStringLiteral("未知操作");
        }

        if (mutated) {
            if (!candidate.saveConfig()) {
                reply(s, 500, jsonError("配置文件保存失败")); return;
            }
            config = std::move(candidate);
            runtime_config::publish();
        }
    }
    if (!errMsg.isEmpty()) { reply(s, 400, jsonError(errMsg)); return; }
    if (mutated) {
        ConfigBridge::instance().syncFromRuntime();
        ConfigManager::instance().notifyRuntimeReloaded();
        emit activity(QStringLiteral("%1 执行了操作：%2").arg(s->peerAddress().toString(), action));
    }
    reply(s, 200, QJsonDocument(state()).toJson(QJsonDocument::Compact));
}
void LanTuningServer::apply(QTcpSocket* s, const QJsonObject& request) {
    if (lastWrite_.isValid() && lastWrite_.elapsed() < 150) {
        reply(s, 429, jsonError("操作过快，请稍后重试")); return;
    }
    lastWrite_.start();
    if (!request.value("scope").isString() || !request.value("changes").isObject() ||
        !request.value("revision").isString() || request.value("changes").toObject().isEmpty()) {
        reply(s, 400, jsonError("没有有效的参数修改")); return;
    }
    {
        std::lock_guard<std::recursive_mutex> lock(configMutex);
        if (request.value("revision") != snapshot(config).value("revision")) {
            reply(s, 409, jsonError("本机或另一浏览器已修改配置，请先重新读取，再应用修改")); return;
        }
        Config candidate = config;
        Fields fields(request.value("changes").toObject());
        const auto scope = request.value("scope").toString();
        if (scope == "global") globalFields(fields, candidate);
        else {
            bool ok = false;
            const int i = scope.mid(7).toInt(&ok);
            if (!scope.startsWith("hotkey:") || !ok || i < 0 || i >= int(candidate.hotkeys.size())) {
                reply(s, 404, jsonError("热键配置已不存在")); return;
            }
            hotkeyFields(fields, candidate.hotkeys[i]);
            aimSourceFields(fields, candidate, i);
        }
        const auto error = fields.validate();
        if (!error.isEmpty()) { reply(s, 400, jsonError(error)); return; }
        // Same serialization as desktop saves; report write failures rather
        // than claiming an unsaved update succeeded. No hardware reconfigure.
        if (!candidate.saveConfig()) { reply(s, 500, jsonError("配置文件保存失败，参数未应用")); return; }
        config = std::move(candidate);
        runtime_config::publish();
    }
    ConfigBridge::instance().syncFromRuntime();
    ConfigManager::instance().notifyRuntimeReloaded();
    emit activity(QStringLiteral("%1 已应用并保存参数").arg(s->peerAddress().toString()));
    reply(s, 200, QJsonDocument(state()).toJson(QJsonDocument::Compact));
}
