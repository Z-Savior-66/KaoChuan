#pragma once
#include "runtime/ballistic_playback.h"
#include <QRegularExpression>
#include <QStringConverter>
#include <QXmlStreamReader>
#include <QStringList>

namespace ballistic_file {
inline QString toText(const std::vector<BallisticStep>& steps) {
    QStringList rows;
    for (const auto& s : steps) rows << QStringLiteral("%1,%2,%3").arg(s.waitMs).arg(s.dx).arg(s.dy);
    return rows.join('\n');
}

inline std::vector<BallisticStep> parseRows(const QString& text, QString& error) {
    std::vector<BallisticStep> out;
    static const QRegularExpression row(QStringLiteral(R"(^\s*(\d+)(?:\s*,\s*|\s+)([+-]?\d+)(?:\s*,\s*|\s+)([+-]?\d+)\s*$)"));
    const auto lines = text.split('\n');
    for (qsizetype i=0; i<lines.size(); ++i) {
        const auto line=lines[i].trimmed();
        if (line.isEmpty() || line.startsWith('#') || (i==0 && line.compare("wait_ms,dx,dy",Qt::CaseInsensitive)==0)) continue;
        const auto m=row.match(line);
        bool a=false,b=false,c=false;
        BallisticStep s{m.captured(1).toInt(&a),m.captured(2).toInt(&b),m.captured(3).toInt(&c)};
        if (!m.hasMatch() || !a || !b || !c || !runtime::ballistics::validStep(s) || out.size()>=runtime::ballistics::maxSteps) {
            error=QStringLiteral("第 %1 行无效。每行填写等待毫秒、水平位移、垂直位移。").arg(i+1); return {};
        }
        out.push_back(s);
    }
    if (!runtime::ballistics::valid(out)) {error=QStringLiteral("需要至少一次位移，整段时长最多 180 秒。"); return {};}
    return out;
}

inline std::vector<BallisticStep> readFile(const QByteArray& data, QString& error) {
    if (data.isEmpty() || data.size()>1024*1024) {error=QStringLiteral("文件为空或超过 1 MB。");return {};}
    auto encoding=QStringConverter::encodingForData(data).value_or(QStringConverter::Utf8);
    QStringDecoder decoder(encoding); const QString text=decoder(data);
    if (decoder.hasError() || text.contains(QChar::Null)) {
        error=QStringLiteral("此二进制文件需要先从奥斯卡导出可读指令。");return {};
    }
    if (!text.trimmed().startsWith('<')) return parseRows(text,error);
    QXmlStreamReader xml(text);
    QStringList path,programs;
    while (!xml.atEnd()) {
        xml.readNext();
        if (xml.isDTD() || xml.isEntityReference()) {error=QStringLiteral("不支持此 XML 声明。"); return {};}
        if (xml.isStartElement()) {
            path << xml.name().toString();
            if (path.size()>32) {error=QStringLiteral("XML 嵌套过深。");return {};}
            if (path.size()==4 && path[0]=="Root" && path[1]=="DefaultMacro" && path[3]=="Syntax") {
                const QString code=xml.readElementText().trimmed();
                if (!code.isEmpty()) {
                    if (path[2]!="KeyDown" && path[2]!="Key") {error=QStringLiteral("含有独立松键指令，无法作为单段弹道导入。");return {};}
                    programs << code;
                }
                path.removeLast();
            }
        } else if (xml.isEndElement() && !path.empty()) path.removeLast();
    }
    if (xml.hasError() || programs.size()!=1) {error=QStringLiteral("需要一个有效的按下动作脚本。");return {};}
    QStringList rows;
    int wait=0;
    static const QRegularExpression delay(R"(^Delay\s+(\d+)(?:\s+ms)?$)", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression move(R"(^MoveR\s+([+-]?\d+)\s+([+-]?\d+)$)",QRegularExpression::CaseInsensitiveOption);
    for (auto line : programs.front().split('\n')) {
        line=line.trimmed(); if(line.isEmpty())continue;
        auto m=delay.match(line);
        if (m.hasMatch()) {
            bool ok; int n=m.captured(1).toInt(&ok);
            if(!ok || n>60000 || wait>60000-n){error=QStringLiteral("等待时间超出范围。");return {};}
            wait+=n;continue;
        }
        m=move.match(line);
        if (!m.hasMatch()) {error=QStringLiteral("含有弹道位移以外的指令：%1").arg(line.left(40));return {};}
        rows << QStringLiteral("%1,%2,%3").arg(wait).arg(m.captured(1),m.captured(2));wait=0;
    }
    if(wait)rows<<QStringLiteral("%1,0,0").arg(wait);
    return parseRows(rows.join('\n'),error);
}

inline std::vector<control::Vec2> preview(const std::vector<BallisticStep>& steps) {
    std::vector<control::Vec2> path{{}};
    double scale=1.;
    for (const auto& s:steps) {
        path.push_back(path.back()+control::Vec2{double(s.dx),double(s.dy)});
        scale=std::max({scale,std::abs(path.back().x),std::abs(path.back().y)});
    }
    for (auto& p:path) p=p*(1./scale);
    return path;
}
}
