#pragma once

#include <QApplication>
#include <QColor>
#include <QComboBox>
#include <QFont>
#include <QFontDatabase>
#include <QLineEdit>
#include <QPalette>
#include <QStyleFactory>

namespace ApotheosisTheme {

inline void loadBundledFonts() {
    static bool loaded = false;
    if (loaded)
        return;
    loaded = true;

    static constexpr const char* kFontResources[] = {
        ":/fonts/Archivo-400.ttf",
        ":/fonts/Archivo-500.ttf",
        ":/fonts/Archivo-600.ttf",
        ":/fonts/Archivo-700.ttf",
        ":/fonts/Archivo-800.ttf",
        ":/fonts/Archivo-900.ttf",
        ":/fonts/ArchivoSemiExpanded-600.ttf",
        ":/fonts/ArchivoSemiExpanded-700.ttf",
        ":/fonts/ArchivoSemiExpanded-800.ttf",
        ":/fonts/ArchivoExpanded-700.ttf",
        ":/fonts/ArchivoExpanded-800.ttf",
        ":/fonts/ArchivoExpanded-900.ttf",
    };
    for (const char* res : kFontResources) {
        QFontDatabase::addApplicationFont(QString::fromLatin1(res));
    }
}

inline void apply(QApplication& app) {
    if (QStyle* fusion = QStyleFactory::create(QStringLiteral("Fusion"))) {
        app.setStyle(fusion);
    }

    loadBundledFonts();

    QFont font = app.font();
    font.setFamilies({
        QStringLiteral("Archivo"),
        QStringLiteral("PingFang SC"),
        QStringLiteral("Microsoft YaHei UI"),
        QStringLiteral("Microsoft YaHei"),
        QStringLiteral("Noto Sans CJK SC"),
    });
    if (font.pointSize() <= 0 && font.pixelSize() <= 0) {
        font.setPixelSize(13);
    }
    app.setFont(font);

    QPalette pal;
    pal.setColor(QPalette::Window, QColor(0x11, 0x12, 0x16));
    pal.setColor(QPalette::WindowText, QColor(0xF0, 0xED, 0xE6));
    pal.setColor(QPalette::Base, QColor(0x14, 0x14, 0x16));
    pal.setColor(QPalette::AlternateBase, QColor(0x19, 0x19, 0x1C));
    pal.setColor(QPalette::ToolTipBase, QColor(0x1D, 0x1D, 0x20));
    pal.setColor(QPalette::ToolTipText, QColor(0xF0, 0xED, 0xE6));
    pal.setColor(QPalette::Text, QColor(0xF0, 0xED, 0xE6));
    pal.setColor(QPalette::Button, QColor(0x1F, 0x1F, 0x23));
    pal.setColor(QPalette::ButtonText, QColor(0xF0, 0xED, 0xE6));
    pal.setColor(QPalette::BrightText, QColor(0xE9, 0xCD, 0x8A));
    pal.setColor(QPalette::Link, QColor(0xD5, 0xB5, 0x6B));
    pal.setColor(QPalette::Highlight, QColor(0xD5, 0xB5, 0x6B));
    pal.setColor(QPalette::HighlightedText, QColor(0x11, 0x12, 0x16));
    pal.setColor(QPalette::PlaceholderText, QColor(0x7A, 0x75, 0x6B));
    pal.setColor(QPalette::Mid, QColor(0x30, 0x2E, 0x28));
    pal.setColor(QPalette::Dark, QColor(0x0C, 0x0C, 0x0E));
    pal.setColor(QPalette::Light, QColor(0x2C, 0x30, 0x38));

    pal.setColor(QPalette::Disabled, QPalette::WindowText, QColor(0x6D, 0x68, 0x5F));
    pal.setColor(QPalette::Disabled, QPalette::Text, QColor(0x6D, 0x68, 0x5F));
    pal.setColor(QPalette::Disabled, QPalette::ButtonText, QColor(0x6D, 0x68, 0x5F));
    pal.setColor(QPalette::Disabled, QPalette::Highlight, QColor(0x3A, 0x38, 0x30));
    pal.setColor(QPalette::Disabled, QPalette::HighlightedText, QColor(0x9E, 0x98, 0x8C));

    app.setPalette(pal);
}

}  // namespace ApotheosisTheme
