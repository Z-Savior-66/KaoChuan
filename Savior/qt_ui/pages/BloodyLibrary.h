#pragma once

#include "pages/BallisticFile.h"
#include <QCryptographicHash>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <charconv>
#include <string_view>

namespace bloody_library {
inline const QJsonArray& records() {
    static const QJsonArray entries = [] {
        QFile file(QStringLiteral(":/ballistics/sources.dat"));
        if (!file.open(QIODevice::ReadOnly)) return QJsonArray{};
        return QJsonDocument::fromJson(qUncompress(file.readAll())).array();
    }();
    return entries;
}

inline const QJsonArray& recoilRecords() {
    static const QJsonArray playable = [] {
        QJsonArray result;
        for (const auto& entry : records()) {
            if (!entry.toObject().value("timeline").toString().isEmpty()) result.append(entry);
        }
        return result;
    }();
    return playable;
}

inline void append(const QJsonObject& row, std::vector<AimpointRecoilProfile>& profiles, QStringList& skipped) {
    const QFileInfo source(row.value("path").toString());
    QString error;
    const QString sequence = row.value("timeline").toString();
    if (sequence.isEmpty()) {
        skipped << source.fileName() + QStringLiteral(" · ") + row.value("status").toString(QStringLiteral("没有可用弹道"));
        return;
    }
    auto steps = ballistic_file::parseRows(sequence, error);
    if (steps.empty()) {
        skipped << source.fileName() + QStringLiteral(" · ") + error;
        return;
    }
    AimpointRecoilProfile profile;
    profile.name = (source.path() + QStringLiteral(" · ") + source.completeBaseName()).left(64).toStdString();
    profile.steps = std::move(steps);
    profiles.push_back(std::move(profile));
}

struct Builtin {
    std::string path;
    AimpointRecoilProfile profile;
};

inline const std::vector<Builtin>& builtins() {
    static const std::vector<Builtin> catalog{};
    return catalog;
}

inline int customId(const std::string& id) {
    if (id.rfind("c:", 0) != 0) return 0;
    int index = 0;
    const char* end = id.data() + id.size();
    const auto result = std::from_chars(id.data() + 2, end, index);
    return result.ec == std::errc{} && result.ptr == end && index > 0 ? index : 0;
}

inline const AimpointRecoilProfile& builtinProfile(const Config& config, const std::string& id,
                                                   const Builtin& entry) {
    const auto edit = config.ballistic_builtin_edits.find(id);
    return edit != config.ballistic_builtin_edits.end() ? edit->second : entry.profile;
}

inline const AimpointRecoilProfile* find(const Config& config, const std::string& id) {
    if (id.rfind("b:", 0) == 0) {
        const auto& source = builtins();
        const auto entry = std::find_if(source.begin(), source.end(),
            [&](const Builtin& item) { return std::string_view(id).substr(2) == item.path; });
        return entry == source.end() ? nullptr : &builtinProfile(config, id, *entry);
    }
    const int index = customId(id);
    if (index <= 0 || size_t(index) > config.aimpoint_recoil_profiles.size()) return nullptr;
    const auto& profile = config.aimpoint_recoil_profiles[index-1];
    return profile.steps.empty() ? nullptr : &profile;
}

inline bool importOriginal(const QByteArray& bytes, const QFileInfo& source,
                           std::vector<AimpointRecoilProfile>& profiles, QStringList& skipped) {
    const QString hash = QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
    if (hash == QStringLiteral("793e0fe3fabc1d3e41656172fc74a7803ebbf7548387a4941b1ac83c1a4b0c2d")) {
        for (const auto& entry : recoilRecords()) append(entry.toObject(), profiles, skipped);
        return true;
    }
    QJsonObject match;
    for (const auto& entry : records()) {
        const auto row = entry.toObject();
        if (row.value("sha256").toString() != hash) continue;
        const QString name = row.value("path").toString();
        if (match.isEmpty()) match = row;
        if (source.absoluteFilePath().endsWith('/' + name, Qt::CaseInsensitive)) {
            match = row;
            break;
        }
        if (source.fileName().compare(QFileInfo(name).fileName(), Qt::CaseInsensitive) == 0) match = row;
    }
    if (match.isEmpty()) return false;
    append(match, profiles, skipped);
    return true;
}
}
