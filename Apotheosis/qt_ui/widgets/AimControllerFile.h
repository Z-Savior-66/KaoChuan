#pragma once

#include "config.h"
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <cmath>

namespace aim_controller_file {
struct Field {
    const char* name;
    float control::RecoveredPidConfig::* member;
    double low, high;
};
inline constexpr Field fields[] = {
    {"kp_x", &control::RecoveredPidConfig::kpX, 0, 50},
    {"ki_x", &control::RecoveredPidConfig::kiX, 0, 10},
    {"kd_x", &control::RecoveredPidConfig::kdX, 0, 10},
    {"kp_y", &control::RecoveredPidConfig::kpY, 0, 50},
    {"ki_y", &control::RecoveredPidConfig::kiY, 0, 10},
    {"kd_y", &control::RecoveredPidConfig::kdY, 0, 10},
    {"ff_x", &control::RecoveredPidConfig::feedforwardX, 0, 10},
    {"ff_y", &control::RecoveredPidConfig::feedforwardY, 0, 10},
    {"deadzone_x", &control::RecoveredPidConfig::deadzoneX, 0, 200},
    {"deadzone_y", &control::RecoveredPidConfig::deadzoneY, 0, 200},
    {"hard_deadzone_x_percent", &control::RecoveredPidConfig::hardDeadzoneX, 0, 100},
    {"hard_deadzone_y_percent", &control::RecoveredPidConfig::hardDeadzoneY, 0, 100},
    {"follow_x", &control::RecoveredPidConfig::followX, 0, 50},
    {"follow_y", &control::RecoveredPidConfig::followY, 0, 50},
    {"lead_half_box", &control::RecoveredPidConfig::leadHalfBox, 0, control::kMaxLeadHalfBox},
    {"motion_pixels_per_count_x", &control::RecoveredPidConfig::motionPixelsPerCountX, .02, 20},
    {"motion_pixels_per_count_y", &control::RecoveredPidConfig::motionPixelsPerCountY, .02, 20},
    {"motion_delay_ms", &control::RecoveredPidConfig::motionDelayMs, -1, 200},
    {"max_pixel", &control::RecoveredPidConfig::smoothMaxPixel, 0, 1000},
    {"segment", &control::RecoveredPidConfig::segment, 1, 10},
};

inline QJsonObject bank(const control::RecoveredPidConfig& source) {
    const auto pid=control::simpleBallisticProfile(source);
    QJsonObject object;
    object.insert(QStringLiteral("algorithm"), control::cleanPidAlgorithm(pid.algorithm));
    for (const auto& field : fields)
        object.insert(QString::fromLatin1(field.name), double(pid.*field.member));
    object.insert("ballistic_strength",double(pid.ballisticStrength));
    object.insert("ballistic_max_time_ms",double(pid.ballisticMaxTimeMs));
    object.insert("ballistic_max_offset_percent",double(pid.ballisticMaxOffsetPercent));
    const auto axes=control::resolvedBallisticAxes(pid);
    object.insert("ballistic_strength_y",double(axes.ballisticStrengthY));
    object.insert("ballistic_max_time_ms_y",double(axes.ballisticMaxTimeMsY));
    object.insert("ballistic_max_offset_percent_y",double(axes.ballisticMaxOffsetPercentY));
    object.insert("ballistic_revision",2);
    object.insert(QStringLiteral("segment_enabled"), pid.segmentEnabled);
    QJsonObject prediction;
    control::predictionFields(pid.prediction,[&](const std::string& name,float value,double,double){
        prediction.insert(QString::fromStdString(name),double(value));
    });
    object.insert("prediction",prediction);
    return object;
}

inline bool readBank(const QJsonValue& value, control::RecoveredPidConfig& pid, QString& error,
                     bool requireAlgorithm = false) {
    if (!value.isObject()) { error = QStringLiteral("缺少控制器参数组"); return false; }
    const auto object = value.toObject();
    control::RecoveredPidConfig loaded;
    loaded.ballisticRevision=1;
    const auto algorithm = object.value(QStringLiteral("algorithm"));
    if (!algorithm.isUndefined() || requireAlgorithm) {
        const double mode = algorithm.toDouble(-1);
        if (!algorithm.isDouble() || !std::isfinite(mode) || std::floor(mode) != mode || mode < 0 || mode >= control::kPidAlgorithmCount) {
            error = QStringLiteral("控制方案无效"); return false;
        }
        loaded.algorithm = int(mode);
    }
    for (const auto& field : fields) {
        const auto key = QString::fromLatin1(field.name);
        const auto entry = object.value(key);
        const double number = entry.toDouble();
        // Account for the representable float at the lower conversion bound.
        const double low = double(float(field.low)), high = double(float(field.high));
        if (!entry.isDouble() || !std::isfinite(number) || number < low || number > high ||
            (key == QStringLiteral("motion_delay_ms") && number < 0 && number != -1)) {
            error = QStringLiteral("参数 %1 缺失或超出范围").arg(key); return false;
        }
        loaded.*field.member = float(number);
    }
    const Field ballisticFields[]{
        {"ballistic_strength",&control::RecoveredPidConfig::ballisticStrength,0,5},
        {"ballistic_max_time_ms",&control::RecoveredPidConfig::ballisticMaxTimeMs,0,2000},
        {"ballistic_max_offset_percent",&control::RecoveredPidConfig::ballisticMaxOffsetPercent,0,100}};
    for(const auto& field:ballisticFields){const auto entry=object.value(field.name);
        if(entry.isUndefined() && loaded.algorithm!=3)continue;
        if(!entry.isDouble() || !std::isfinite(entry.toDouble()) || entry.toDouble()<field.low || entry.toDouble()>field.high){
            error=QStringLiteral("弹道提前参数缺失或超出范围");return false;}
        loaded.*field.member=float(entry.toDouble());
    }
    const Field yFields[]{
        {"ballistic_strength_y",&control::RecoveredPidConfig::ballisticStrengthY,0,5},
        {"ballistic_max_time_ms_y",&control::RecoveredPidConfig::ballisticMaxTimeMsY,0,2000},
        {"ballistic_max_offset_percent_y",&control::RecoveredPidConfig::ballisticMaxOffsetPercentY,0,100}};
    for(const auto& field:yFields){const auto entry=object.value(field.name);
        if(entry.isUndefined())continue; // v1..v4 shared-axis files inherit X once.
        if(!entry.isDouble()||!std::isfinite(entry.toDouble())||entry.toDouble()<field.low||entry.toDouble()>field.high){
            error=QStringLiteral("Y 弹道提前参数超出范围");return false;}
        loaded.*field.member=float(entry.toDouble());
    }
    if(object.contains("ballistic_revision")){
        const auto revision=object.value("ballistic_revision");
        if(!revision.isDouble()||(revision.toDouble()!=1&&revision.toDouble()!=2)){
            error=QStringLiteral("弹道预测版本无效");return false;}
        loaded.ballisticRevision=float(revision.toDouble());
    }
    loaded=control::simpleBallisticProfile(loaded);
    if(object.contains("prediction")){
        if(!object.value("prediction").isObject()){error=QStringLiteral("预测参数无效");return false;}
        const auto prediction=object.value("prediction").toObject();bool valid=true;
        control::predictionFields(loaded.prediction,[&](const std::string& name,float& value,double lo,double hi){
            const auto entry=prediction.value(QString::fromStdString(name));
            if(entry.isUndefined())return;
            const double number=entry.toDouble();
            if(!entry.isDouble()||!std::isfinite(number)||number<lo||number>hi||
               (control::predictionIntegerField(name)&&std::floor(number)!=number)||
               (name.rfind("x_",0)==0&&number<0&&number!=-1)){valid=false;return;}
            value=float(number);
        });
        if(!valid){error=QStringLiteral("预测参数超出范围");return false;}
    }
    const auto segment = object.value(QStringLiteral("segment_enabled"));
    if (!segment.isBool()) { error = QStringLiteral("分段开关无效"); return false; }
    loaded.segmentEnabled = segment.toBool();
    control::enforceBallisticGains(loaded);
    pid = loaded;
    return true;
}

inline QJsonObject parameterBanks(const HotkeyProfile& profile){
    QJsonObject result;const QString names[]{"default","secondary","scope"};
    for(int i=0;i<3;++i){QJsonObject modes;const auto saved=hotkey_pid::snapshot(profile,i);
        for(int mode=0;mode<control::kPidAlgorithmCount;++mode)modes.insert(QString::number(mode),bank(saved.algorithms[mode]));
        result.insert(names[i],modes);
    }
    return result;
}
inline bool save(const QString& path, const HotkeyProfile& profile, QString& error) {
    const QJsonObject root {
        {QStringLiteral("format"), QStringLiteral("apotheosis-aim-controller")},
        {QStringLiteral("version"), 5},
        {QStringLiteral("algorithm_parameters"),parameterBanks(profile)},
        {QStringLiteral("enabled"), profile.ctl_enabled},
        {QStringLiteral("scope_mode"), profile.scope_ctl_enabled},
        {QStringLiteral("default"), bank(profile.recovered_pid)},
        {QStringLiteral("secondary"), bank(profile.recovered_secondary_pid)},
        {QStringLiteral("scope"), bank(profile.recovered_scope_pid)}
    };
    const auto bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        error = QStringLiteral("写入失败：%1").arg(file.errorString()); return false;
    }
    return true;
}

inline bool load(const QString& path, HotkeyProfile& profile, QString& error) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        error = QStringLiteral("读取失败：%1").arg(file.errorString()); return false;
    }
    if (file.size() > 256*1024) { error = QStringLiteral("控制器文件过大"); return false; }
    QJsonParseError parseError;
    const auto doc = QJsonDocument::fromJson(file.readAll(), &parseError);
    const auto root = doc.object();
    if(root.value("version").toInt()<5&&file.size()>65536){error=QStringLiteral("旧版控制器文件过大");return false;}
    if (parseError.error != QJsonParseError::NoError || !doc.isObject() ||
        root.value(QStringLiteral("format")).toString() != QStringLiteral("apotheosis-aim-controller") ||
        (root.value(QStringLiteral("version")).toDouble(-1) != 1 &&
         root.value(QStringLiteral("version")).toDouble(-1) != 2 &&
         root.value(QStringLiteral("version")).toDouble(-1) != 3 &&
         root.value(QStringLiteral("version")).toDouble(-1) != 4 &&
         root.value(QStringLiteral("version")).toDouble(-1) != 5)) {
        error = QStringLiteral("不是支持的瞄准控制器文件"); return false;
    }
    const auto enabled = root.value(QStringLiteral("enabled"));
    const auto scopeMode = root.value(QStringLiteral("scope_mode"));
    if (!enabled.isBool() || !scopeMode.isDouble() ||
        (scopeMode.toDouble() != 0 && scopeMode.toDouble() != 1)) {
        error = QStringLiteral("控制器开关或开镜模式无效"); return false;
    }
    // Validate every bank before changing any live setting.
    HotkeyProfile loaded;
    const bool requireAlgorithm = root.value(QStringLiteral("version")).toInt() >= 2;
    if (!readBank(root.value(QStringLiteral("default")), loaded.recovered_pid, error, requireAlgorithm) ||
        !readBank(root.value(QStringLiteral("secondary")), loaded.recovered_secondary_pid, error, requireAlgorithm) ||
        !readBank(root.value(QStringLiteral("scope")), loaded.recovered_scope_pid, error, requireAlgorithm)) return false;
    if(root.value("version").toInt()<4 &&
       (loaded.recovered_pid.algorithm==3 || loaded.recovered_secondary_pid.algorithm==3 || loaded.recovered_scope_pid.algorithm==3)){
        error=QStringLiteral("弹道观测 PID 需要 v4 控制器文件");return false;
    }
    const QString names[]{"default","secondary","scope"};
    if(root.value("version").toInt()<5 && (loaded.recovered_pid.algorithm==4 || loaded.recovered_secondary_pid.algorithm==4 || loaded.recovered_scope_pid.algorithm==4)){
        error=QStringLiteral("预测 PID 需要 v5 控制器文件");return false;
    }
    for(int i=0;i<3;++i){
        auto& saved=loaded.pid_parameters[i];saved.seed(hotkey_pid::active(loaded,i));
        if(root.value("version").toInt()>=3){
            const auto groups=root.value("algorithm_parameters");
            if(!groups.isObject()||!groups.toObject().value(names[i]).isObject()){error=QStringLiteral("缺少各控制方案的独立参数");return false;}
            const auto modes=groups.toObject().value(names[i]).toObject();
            for(int mode=0;mode<(root.value("version").toInt()>=5?control::kPidAlgorithmCount:root.value("version").toInt()>=4?4:3);++mode){
                if(!readBank(modes.value(QString::number(mode)),saved.algorithms[mode],error,true))return false;
                if(saved.algorithms[mode].algorithm!=mode){error=QStringLiteral("控制方案参数编号不匹配");return false;}
            }
        }
        if(root.value("version").toInt()<5){saved.algorithms[4]=saved.algorithms[1];saved.algorithms[4].algorithm=4;}
        saved.remember(hotkey_pid::active(loaded,i));
        if(root.value("version").toInt()<4){saved.algorithms[3]=saved.algorithms[1];saved.algorithms[3].algorithm=3;control::enforceBallisticGains(saved.algorithms[3]);}

    }
    if(root.value("version").toInt()<4)hotkey_pid::promoteClassic(loaded);
    hotkey_pid::promoteRetired(loaded);
    profile.ctl_enabled = enabled.toBool();
    profile.scope_ctl_enabled = scopeMode.toInt();
    profile.recovered_pid = loaded.recovered_pid;
    profile.recovered_secondary_pid = loaded.recovered_secondary_pid;
    profile.recovered_scope_pid = loaded.recovered_scope_pid;
    profile.pid_parameters=loaded.pid_parameters;
    return true;
}
}
