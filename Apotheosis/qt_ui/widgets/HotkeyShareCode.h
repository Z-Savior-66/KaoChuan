#pragma once

#include "config/config.h"

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

#include <algorithm>

namespace hotkey_share {

inline constexpr const char* kPrefix = "APOTH-HK1:";

inline QJsonObject encodeTrigger(const TriggerParams& t) {
    QJsonObject o;
    o["enabled"] = t.trigger_enabled;
    o["fireMode"] = t.trigger_fire_mode;
    o["mode"] = t.trigger_mode;
    o["fireDelay"] = t.trigger_fire_delay;
    o["delayJitter"] = t.trigger_delay_jitter_ms;
    o["fireDuration"] = t.trigger_fire_duration;
    o["durationJitter"] = t.trigger_duration_jitter_ms;
    o["fireInterval"] = t.trigger_fire_interval;
    o["intervalJitter"] = t.trigger_interval_jitter_ms;
    o["burstCount"] = t.trigger_burst_count;
    o["clickGap"] = t.trigger_click_gap_ms;
    o["clickGapJitter"] = t.trigger_click_gap_jitter_ms;
    o["clickUntilRelease"] = t.trigger_click_until_release;
    o["lossDelay"] = t.trigger_loss_delay_ms;
    o["confirmFrames"] = t.trigger_confirm_frames;
    o["priorityMode"] = t.trigger_priority_mode;
    o["minZonePx"] = t.trigger_min_zone_px;
    o["yPercent"] = t.trigger_y_percent;
    o["autoScope"] = t.trigger_auto_scope;
    o["scopeDelay"] = t.trigger_scope_delay_ms;
    o["autoStop"] = t.trigger_auto_stop;
    o["stopBefore"] = t.trigger_stop_before_ms;
    o["stopAfter"] = t.trigger_stop_after_ms;
    o["stopRestore"] = t.trigger_stop_restore_ms;
    o["switch31"] = t.trigger_weapon_switch31;
    o["switch31Delay"] = t.trigger_switch31_delay_ms;
    o["flashDisappear"] = t.trigger_flash_disappear_ms;
    o["returnSpeed"] = t.trigger_return_counts_per_second;
    o["returnY"] = t.trigger_return_y_percent;
    o["spinCounts"] = t.trigger_spin_counts_per_turn;
    o["spinDeg"] = t.trigger_spin_step_degrees;
    o["spinMs"] = t.trigger_spin_step_ms;
    o["spinHold"] = t.trigger_spin_hold_ms;
    return o;
}

inline void decodeTrigger(const QJsonObject& o, TriggerParams& t) {
    if (o.isEmpty()) return;
    t.trigger_enabled = o.value("enabled").toBool(t.trigger_enabled);
    t.trigger_fire_mode = std::clamp(o.value("fireMode").toInt(t.trigger_fire_mode), -1, 3);
    t.trigger_mode = std::clamp(o.value("mode").toInt(t.trigger_mode), 0, 2);
    t.trigger_fire_delay = std::clamp(o.value("fireDelay").toInt(t.trigger_fire_delay), 0, 2000);
    t.trigger_delay_jitter_ms = std::clamp(o.value("delayJitter").toInt(t.trigger_delay_jitter_ms), 0, 500);
    t.trigger_fire_duration = std::clamp(o.value("fireDuration").toInt(t.trigger_fire_duration), 0, 2000);
    t.trigger_duration_jitter_ms = std::clamp(o.value("durationJitter").toInt(t.trigger_duration_jitter_ms), 0, 500);
    t.trigger_fire_interval = std::clamp(o.value("fireInterval").toInt(t.trigger_fire_interval), 0, 2000);
    t.trigger_interval_jitter_ms = std::clamp(o.value("intervalJitter").toInt(t.trigger_interval_jitter_ms), 0, 500);
    t.trigger_burst_count = std::clamp(o.value("burstCount").toInt(t.trigger_burst_count), 1, 10);
    t.trigger_click_gap_ms = std::clamp(o.value("clickGap").toInt(t.trigger_click_gap_ms), -1, 2000);
    t.trigger_click_gap_jitter_ms = std::clamp(o.value("clickGapJitter").toInt(t.trigger_click_gap_jitter_ms), -1, 500);
    t.trigger_click_until_release = o.value("clickUntilRelease").toBool(t.trigger_click_until_release);
    t.trigger_loss_delay_ms = std::clamp(o.value("lossDelay").toInt(t.trigger_loss_delay_ms), 0, 1000);
    t.trigger_confirm_frames = std::clamp(o.value("confirmFrames").toInt(t.trigger_confirm_frames), 1, 5);
    t.trigger_priority_mode = std::clamp(o.value("priorityMode").toInt(t.trigger_priority_mode), 0, 1);
    t.trigger_min_zone_px = std::clamp(o.value("minZonePx").toInt(t.trigger_min_zone_px), 0, 100);
    t.trigger_y_percent = std::clamp(o.value("yPercent").toInt(t.trigger_y_percent), 10, 1000);
    t.trigger_auto_scope = std::clamp(o.value("autoScope").toInt(t.trigger_auto_scope), 0, 4);
    t.trigger_scope_delay_ms = std::clamp(o.value("scopeDelay").toInt(t.trigger_scope_delay_ms), 0, 2000);
    t.trigger_auto_stop = std::clamp(o.value("autoStop").toInt(t.trigger_auto_stop), 0, 3);
    t.trigger_stop_before_ms = std::clamp(o.value("stopBefore").toInt(t.trigger_stop_before_ms), 0, 1000);
    t.trigger_stop_after_ms = std::clamp(o.value("stopAfter").toInt(t.trigger_stop_after_ms), 0, 1000);
    t.trigger_stop_restore_ms = std::clamp(o.value("stopRestore").toInt(t.trigger_stop_restore_ms), 0, 2000);
    t.trigger_weapon_switch31 = o.value("switch31").toBool(t.trigger_weapon_switch31);
    t.trigger_switch31_delay_ms = std::clamp(o.value("switch31Delay").toInt(t.trigger_switch31_delay_ms), 0, 2000);
    t.trigger_flash_disappear_ms = std::clamp(o.value("flashDisappear").toInt(t.trigger_flash_disappear_ms), 0, 2000);
    t.trigger_return_counts_per_second = std::clamp(o.value("returnSpeed").toInt(t.trigger_return_counts_per_second), 12000, 40000);
    t.trigger_return_y_percent = std::clamp(o.value("returnY").toInt(t.trigger_return_y_percent), 0, 150);
    t.trigger_spin_counts_per_turn = std::clamp(o.value("spinCounts").toInt(t.trigger_spin_counts_per_turn), 100, 200000);
    t.trigger_spin_step_degrees = std::clamp(o.value("spinDeg").toInt(t.trigger_spin_step_degrees), 1, 180);
    t.trigger_spin_step_ms = std::clamp(o.value("spinMs").toInt(t.trigger_spin_step_ms), 10, 1000);
    t.trigger_spin_hold_ms = std::clamp(o.value("spinHold").toInt(t.trigger_spin_hold_ms), 0, 10000);
}

inline QJsonObject encodePid(const control::RecoveredPidConfig& p) {
    QJsonObject o;
    o["algo"] = p.algorithm;
    o["kpX"] = p.kpX; o["kpY"] = p.kpY;
    o["kiX"] = p.kiX; o["kiY"] = p.kiY;
    o["kdX"] = p.kdX; o["kdY"] = p.kdY;
    o["ffX"] = p.motionPixelsPerCountX; o["ffY"] = p.motionPixelsPerCountY;
    o["feedX"] = p.feedforwardX; o["feedY"] = p.feedforwardY;
    o["followX"] = p.followX; o["followY"] = p.followY;
    o["lead"] = p.leadHalfBox;
    o["deadX"] = p.deadzoneX; o["deadY"] = p.deadzoneY;
    o["hardDeadX"] = p.hardDeadzoneX; o["hardDeadY"] = p.hardDeadzoneY;
    o["smoothMax"] = p.smoothMaxPixel;
    o["segEn"] = p.segmentEnabled; o["seg"] = p.segment;
    return o;
}

inline void decodePid(const QJsonObject& o, control::RecoveredPidConfig& p) {
    if (o.isEmpty()) return;
    p.algorithm = control::cleanPidAlgorithm(o.value("algo").toInt(p.algorithm));
    p.kpX = static_cast<float>(o.value("kpX").toDouble(p.kpX));
    p.kpY = static_cast<float>(o.value("kpY").toDouble(p.kpY));
    p.kiX = static_cast<float>(o.value("kiX").toDouble(p.kiX));
    p.kiY = static_cast<float>(o.value("kiY").toDouble(p.kiY));
    p.kdX = static_cast<float>(o.value("kdX").toDouble(p.kdX));
    p.kdY = static_cast<float>(o.value("kdY").toDouble(p.kdY));
    p.motionPixelsPerCountX = static_cast<float>(std::clamp(o.value("ffX").toDouble(p.motionPixelsPerCountX), 0.02, 20.0));
    p.motionPixelsPerCountY = static_cast<float>(std::clamp(o.value("ffY").toDouble(p.motionPixelsPerCountY), 0.02, 20.0));
    p.feedforwardX = static_cast<float>(o.value("feedX").toDouble(p.feedforwardX));
    p.feedforwardY = static_cast<float>(o.value("feedY").toDouble(p.feedforwardY));
    p.followX = static_cast<float>(o.value("followX").toDouble(p.followX));
    p.followY = static_cast<float>(o.value("followY").toDouble(p.followY));
    p.leadHalfBox = static_cast<float>(o.value("lead").toDouble(p.leadHalfBox));
    p.deadzoneX = static_cast<float>(o.value("deadX").toDouble(p.deadzoneX));
    p.deadzoneY = static_cast<float>(o.value("deadY").toDouble(p.deadzoneY));
    p.hardDeadzoneX = static_cast<float>(o.value("hardDeadX").toDouble(p.hardDeadzoneX));
    p.hardDeadzoneY = static_cast<float>(o.value("hardDeadY").toDouble(p.hardDeadzoneY));
    p.smoothMaxPixel = static_cast<float>(o.value("smoothMax").toDouble(p.smoothMaxPixel));
    p.segmentEnabled = o.value("segEn").toBool(p.segmentEnabled);
    p.segment = static_cast<float>(o.value("seg").toDouble(p.segment));
}

inline QString encode(const HotkeyProfile& hk) {
    QJsonObject root;
    root["v"] = 1;
    root["name"] = QString::fromUtf8(hk.name.c_str());
    root["enabled"] = hk.enabled;
    root["ctlEnabled"] = hk.ctl_enabled;
    root["fovX"] = hk.fovX;
    root["fovY"] = hk.fovY;
    root["aimDelay"] = hk.aim_delay_ms;
    root["switchDelay"] = hk.target_switch_delay_ms;
    root["unlockX"] = hk.unlock_x;
    root["unlockY"] = hk.unlock_y;
    root["nearestY"] = hk.ctl_nearest_y;
    root["keysChord"] = hk.keys_chord;
    QJsonArray keys;
    for (const auto& k : hk.keys) keys.append(QString::fromUtf8(k.c_str()));
    root["keys"] = keys;

    QJsonArray aimClasses;
    for (const auto& c : hk.aim_classes) {
        QJsonObject co;
        co["id"] = c.class_id;
        co["x"] = c.x_offset;
        co["xMax"] = c.x_offset_max;
        co["y"] = c.y_offset;
        co["yMax"] = c.y_offset_max;
        co["mode"] = c.offset_mode;
        co["pxX"] = c.pixel_x_min;
        co["pxXMax"] = c.pixel_x_max;
        co["pxY"] = c.pixel_y_min;
        co["pxYMax"] = c.pixel_y_max;
        aimClasses.append(co);
    }
    root["aimClasses"] = aimClasses;

    QJsonArray trigClasses;
    for (const auto& c : hk.trigger_classes) {
        QJsonObject co;
        co["id"] = c.class_id;
        co["x"] = c.x_offset;
        co["y"] = c.y_offset;
        co["rx"] = c.range_x_percent;
        co["ry"] = c.range_y_percent;
        trigClasses.append(co);
    }
    root["trigClasses"] = trigClasses;

    root["pid"] = encodePid(hk.recovered_pid);
    root["scopePid"] = encodePid(hk.recovered_scope_pid);
    root["secPid"] = encodePid(hk.recovered_secondary_pid);
    root["trigger"] = encodeTrigger(triggerParamsOf(hk));
    root["secTriggerCustom"] = hk.secondary_trigger_custom;
    if (hk.secondary_trigger_custom)
        root["secTrigger"] = encodeTrigger(hk.secondary_trigger);

    const QByteArray raw = QJsonDocument(root).toJson(QJsonDocument::Compact);
    const QByteArray comp = qCompress(raw, 9);
    return QString::fromLatin1(kPrefix) + QString::fromLatin1(comp.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

inline bool decode(const QString& text, HotkeyProfile& out, QString& error) {
    const QString trimmed = text.trimmed();
    const QString prefix = QString::fromLatin1(kPrefix);
    if (!trimmed.startsWith(prefix)) {
        error = QStringLiteral("分享码格式无效（应以 APOTH-HK1: 开头）");
        return false;
    }
    const QByteArray comp = QByteArray::fromBase64(
        trimmed.mid(prefix.size()).toLatin1(), QByteArray::Base64UrlEncoding);
    const QByteArray raw = qUncompress(comp);
    if (raw.isEmpty()) {
        error = QStringLiteral("分享码解压失败，请确认已完整复制");
        return false;
    }
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        error = QStringLiteral("分享码内容损坏");
        return false;
    }
    const QJsonObject root = doc.object();
    HotkeyProfile hk;
    hk.name = root.value("name").toString(QStringLiteral("导入热键")).toStdString();
    hk.enabled = root.value("enabled").toBool(true);
    hk.ctl_enabled = root.value("ctlEnabled").toBool(true);
    hk.fovX = std::clamp(root.value("fovX").toInt(hk.fovX), 10, 4096);
    hk.fovY = std::clamp(root.value("fovY").toInt(hk.fovY), 10, 4096);
    hk.aim_delay_ms = std::clamp(root.value("aimDelay").toInt(hk.aim_delay_ms), 0, 2000);
    hk.target_switch_delay_ms = std::clamp(root.value("switchDelay").toInt(hk.target_switch_delay_ms), 0, 2000);
    hk.unlock_x = root.value("unlockX").toBool(false);
    hk.unlock_y = root.value("unlockY").toBool(false);
    hk.ctl_nearest_y = root.value("nearestY").toBool(false);
    hk.keys_chord = root.value("keysChord").toBool(false);
    hk.keys.clear();
    for (const auto& v : root.value("keys").toArray()) {
        const QString s = v.toString().trimmed();
        if (!s.isEmpty()) hk.keys.push_back(s.toStdString());
    }
    hk.aim_classes.clear();
    for (const auto& v : root.value("aimClasses").toArray()) {
        const auto co = v.toObject();
        HotkeyAimClass c;
        c.class_id = co.value("id").toInt(0);
        c.x_offset = static_cast<float>(std::clamp(co.value("x").toDouble(0.5), 0.0, 1.0));
        c.x_offset_max = static_cast<float>(std::clamp(co.value("xMax").toDouble(c.x_offset), 0.0, 1.0));
        c.y_offset = static_cast<float>(std::clamp(co.value("y").toDouble(0.5), 0.0, 1.0));
        c.y_offset_max = static_cast<float>(std::clamp(co.value("yMax").toDouble(c.y_offset), 0.0, 1.0));
        c.offset_mode = std::clamp(co.value("mode").toInt(0), 0, 1);
        c.pixel_x_min = std::clamp(co.value("pxX").toDouble(0.0), -200.0, 200.0);
        c.pixel_x_max = std::clamp(co.value("pxXMax").toDouble(c.pixel_x_min), -200.0, 200.0);
        c.pixel_y_min = std::clamp(co.value("pxY").toDouble(0.0), -200.0, 200.0);
        c.pixel_y_max = std::clamp(co.value("pxYMax").toDouble(c.pixel_y_min), -200.0, 200.0);
        hk.aim_classes.push_back(c);
    }
    hk.trigger_classes.clear();
    for (const auto& v : root.value("trigClasses").toArray()) {
        const auto co = v.toObject();
        TriggerAimClass c;
        c.class_id = co.value("id").toInt(0);
        c.x_offset = static_cast<float>(std::clamp(co.value("x").toDouble(0.5), 0.0, 1.0));
        c.y_offset = static_cast<float>(std::clamp(co.value("y").toDouble(0.5), 0.0, 1.0));
        c.range_x_percent = std::clamp(co.value("rx").toInt(100), 10, 1000);
        c.range_y_percent = std::clamp(co.value("ry").toInt(100), 10, 1000);
        hk.trigger_classes.push_back(c);
    }
    decodePid(root.value("pid").toObject(), hk.recovered_pid);
    decodePid(root.value("scopePid").toObject(), hk.recovered_scope_pid);
    decodePid(root.value("secPid").toObject(), hk.recovered_secondary_pid);
    TriggerParams tp = triggerParamsOf(hk);
    decodeTrigger(root.value("trigger").toObject(), tp);
    applyTriggerParams(hk, tp);
    hk.secondary_trigger_custom = root.value("secTriggerCustom").toBool(false);
    hk.secondary_trigger = tp;
    if (hk.secondary_trigger_custom)
        decodeTrigger(root.value("secTrigger").toObject(), hk.secondary_trigger);

    out = std::move(hk);
    return true;
}

} // namespace hotkey_share
