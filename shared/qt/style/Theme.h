#pragma once

#include <QAbstractButton>
#include <QAbstractItemView>
#include <QAbstractSlider>
#include <QAbstractSpinBox>
#include <QApplication>
#include <QColor>
#include <QComboBox>
#include <QCoreApplication>
#include <QEvent>
#include <QFont>
#include <QFontDatabase>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPainterPath>
#include <QPalette>
#include <QPen>
#include <QPlainTextEdit>
#include <QProxyStyle>
#include <QSlider>
#include <QStyleFactory>
#include <QStyledItemDelegate>
#include <QTabBar>
#include <QTextEdit>
#include <QTranslator>
#include <QWheelEvent>
#include <QWidget>
#include <cstring>

namespace SaviorTheme {

// 屏蔽 Fusion 默认焦点虚线框，并将 QComboBox 统一为向下展开的标准下拉列表。
class NoFocusRectStyle final : public QProxyStyle {
public:
    using QProxyStyle::QProxyStyle;

    void drawPrimitive(PrimitiveElement element,
                       const QStyleOption* option,
                       QPainter* painter,
                       const QWidget* widget = nullptr) const override {
        if (element == QStyle::PE_FrameFocusRect)
            return;
        QProxyStyle::drawPrimitive(element, option, painter, widget);
    }

    int styleHint(StyleHint hint,
                  const QStyleOption* option = nullptr,
                  const QWidget* widget = nullptr,
                  QStyleHintReturn* returnData = nullptr) const override {
        if (hint == QStyle::SH_ComboBox_Popup)
            return 0;
        return QProxyStyle::styleHint(hint, option, widget, returnData);
    }
};

// 全局界面行为过滤：
// 1. 移除非文本交互控件的键盘焦点，点击非输入区域时清除输入框焦点；
// 2. 禁止滚轮在下拉框、数值框、滑块、页签上误改选项，并将滚轮透传给外层滚动容器。
class GlobalUiEventFilter final : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::Polish) {
            if (auto* w = qobject_cast<QWidget*>(watched)) {
                if (qobject_cast<QAbstractButton*>(w) ||
                    qobject_cast<QAbstractSlider*>(w) ||
                    qobject_cast<QTabBar*>(w)) {
                    w->setFocusPolicy(Qt::NoFocus);
                } else if (auto* combo = qobject_cast<QComboBox*>(w)) {
                    if (!combo->isEditable())
                        combo->setFocusPolicy(Qt::NoFocus);
                    if (!combo->property("_saviorDropdownDelegate").toBool()) {
                        combo->setProperty("_saviorDropdownDelegate", true);
                        combo->setItemDelegate(new QStyledItemDelegate(combo));
                    }
                }
            }
        } else if (event->type() == QEvent::MouseButtonPress) {
            if (auto* clicked = qobject_cast<QWidget*>(watched)) {
                if (QWidget* focused = QApplication::focusWidget()) {
                    if (focused != clicked && !focused->isAncestorOf(clicked) && !isTextInput(clicked)) {
                        focused->clearFocus();
                    }
                }
            }
        } else if (event->type() == QEvent::Wheel) {
            if (auto* w = qobject_cast<QWidget*>(watched)) {
                if (QWidget* blocked = findWheelBlockedControl(w)) {
                    auto* wheel = static_cast<QWheelEvent*>(event);
                    QWidget* target = blocked->parentWidget();
                    while (target && isWheelBlockedSelf(target))
                        target = target->parentWidget();
                    if (target) {
                        QWheelEvent forwarded(
                            target->mapFromGlobal(wheel->globalPosition()),
                            wheel->globalPosition(),
                            wheel->pixelDelta(),
                            wheel->angleDelta(),
                            wheel->buttons(),
                            wheel->modifiers(),
                            wheel->phase(),
                            wheel->inverted(),
                            wheel->source(),
                            wheel->pointingDevice());
                        QCoreApplication::sendEvent(target, &forwarded);
                    }
                    event->accept();
                    return true;
                }
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    static bool isWheelBlockedSelf(const QWidget* w) {
        return qobject_cast<const QComboBox*>(w) ||
               qobject_cast<const QAbstractSpinBox*>(w) ||
               qobject_cast<const QSlider*>(w) ||
               qobject_cast<const QTabBar*>(w);
    }

    static QWidget* findWheelBlockedControl(QWidget* w) {
        // 下拉框弹出的选项列表内部仍允许正常滚轮浏览，只屏蔽未展开的下拉框本体及内嵌输入框。
        if (qobject_cast<QAbstractItemView*>(w))
            return nullptr;
        if (isWheelBlockedSelf(w))
            return w;
        if (qobject_cast<QLineEdit*>(w)) {
            if (QWidget* p = w->parentWidget(); p && isWheelBlockedSelf(p))
                return p;
        }
        return nullptr;
    }

    static bool isTextInput(const QWidget* w) {
        for (const QWidget* cur = w; cur; cur = cur->parentWidget()) {
            if (qobject_cast<const QLineEdit*>(cur) ||
                qobject_cast<const QTextEdit*>(cur) ||
                qobject_cast<const QPlainTextEdit*>(cur) ||
                qobject_cast<const QAbstractSpinBox*>(cur)) {
                return true;
            }
            if (auto* combo = qobject_cast<const QComboBox*>(cur)) {
                if (combo->isEditable())
                    return true;
            }
        }
        return false;
    }
};

// 下拉菜单：文字整齐左对齐，选中项在最右侧绘制矢量对勾图标，替代系统左侧勾选框。
class DropdownMenu final : public QMenu {
public:
    using QMenu::QMenu;

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        // 背景与边框与全局 QMenu 主题一致
        p.setBrush(QColor(0x18, 0x19, 0x1E));
        p.setPen(QPen(QColor(0x3A, 0x36, 0x2C), 1.0));
        p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 6.0, 6.0);

        QAction* active = activeAction();
        for (QAction* act : actions()) {
            if (!act->isVisible())
                continue;
            const QRect r = actionGeometry(act);
            if (r.isEmpty())
                continue;

            if (act->isSeparator()) {
                p.setPen(QPen(QColor(0x2C, 0x2B, 0x26), 1.0));
                const int y = r.center().y();
                p.drawLine(r.left() + 8, y, r.right() - 8, y);
                continue;
            }

            const bool enabled = act->isEnabled();
            const bool hovered = (act == active) && enabled;
            const bool checked = act->isCheckable() && act->isChecked();

            if (hovered) {
                p.setPen(Qt::NoPen);
                p.setBrush(QColor(0x2E, 0x28, 0x1B));
                p.drawRoundedRect(QRectF(r).adjusted(0.0, 1.0, 0.0, -1.0), 4.0, 4.0);
            }

            const QColor textCol = !enabled
                ? QColor(0x6E, 0x69, 0x5F)
                : (hovered || checked ? QColor(0xE9, 0xCD, 0x8A) : QColor(0xEA, 0xE5, 0xD9));
            p.setPen(textCol);
            p.setFont(act->font().resolveMask() ? act->font() : font());

            const QRect textRect = r.adjusted(12, 0, -28, 0);
            const QString text = fontMetrics().elidedText(act->text(), Qt::ElideRight, textRect.width());
            p.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, text);

            if (checked) {
                const qreal cx = r.right() - 14.0;
                const qreal cy = r.center().y() + 0.5;
                QPainterPath checkPath;
                checkPath.moveTo(cx - 4.2, cy + 0.2);
                checkPath.lineTo(cx - 1.1, cy + 3.3);
                checkPath.lineTo(cx + 4.5, cy - 3.2);
                p.setBrush(Qt::NoBrush);
                p.setPen(QPen(enabled ? QColor(0xE9, 0xCD, 0x8A) : QColor(0x6E, 0x69, 0x5F),
                              1.7, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                p.drawPath(checkPath);
            }
        }
    }
};

// 内置 Qt 标准弹窗与控件中文翻译，避免无外部 .qm 文件时按钮回退为英文。
class ChineseUiTranslator final : public QTranslator {
public:
    using QTranslator::QTranslator;

    bool isEmpty() const override { return false; }

    QString translate(const char* context,
                      const char* sourceText,
                      const char* disambiguation = nullptr,
                      int n = -1) const override {
        Q_UNUSED(disambiguation);
        Q_UNUSED(n);
        if (!context || !sourceText)
            return {};

        const bool isQtUiContext =
            std::strcmp(context, "QPlatformTheme") == 0 ||
            std::strcmp(context, "QDialogButtonBox") == 0 ||
            std::strcmp(context, "QMessageBox") == 0 ||
            std::strcmp(context, "QInputDialog") == 0 ||
            std::strcmp(context, "QProgressDialog") == 0 ||
            std::strcmp(context, "QWidgetTextControl") == 0 ||
            std::strcmp(context, "QLineEdit") == 0 ||
            std::strcmp(context, "QPlainTextEdit") == 0;
        if (!isQtUiContext)
            return {};

        struct Entry { const char* src; const char* zh; };
        static constexpr Entry kTable[] = {
            {"OK", "确定"},
            {"&OK", "确定"},
            {"Cancel", "取消"},
            {"&Cancel", "取消"},
            {"Yes", "是"},
            {"&Yes", "是"},
            {"No", "否"},
            {"&No", "否"},
            {"Yes to All", "全是"},
            {"Yes to &All", "全是"},
            {"No to All", "全否"},
            {"N&o to All", "全否"},
            {"Save", "保存"},
            {"&Save", "保存"},
            {"Save All", "全部保存"},
            {"Open", "打开"},
            {"&Open", "打开"},
            {"Close", "关闭"},
            {"&Close", "关闭"},
            {"Apply", "应用"},
            {"&Apply", "应用"},
            {"Reset", "重置"},
            {"Restore Defaults", "恢复默认"},
            {"Discard", "放弃"},
            {"&Discard", "放弃"},
            {"Close without Saving", "不保存并关闭"},
            {"Don't Save", "不保存"},
            {"Abort", "中止"},
            {"&Abort", "中止"},
            {"Retry", "重试"},
            {"&Retry", "重试"},
            {"Ignore", "忽略"},
            {"&Ignore", "忽略"},
            {"Help", "帮助"},
            {"&Help", "帮助"},
            {"Show Details...", "显示详情..."},
            {"Hide Details...", "隐藏详情..."},
            {"&Undo", "撤销"},
            {"&Redo", "重做"},
            {"Cu&t", "剪切"},
            {"&Copy", "复制"},
            {"&Paste", "粘贴"},
            {"Delete", "删除"},
            {"Select All", "全选"},
        };
        for (const auto& item : kTable) {
            if (std::strcmp(sourceText, item.src) == 0)
                return QString::fromUtf8(item.zh);
        }
        return {};
    }
};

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
        app.setStyle(new NoFocusRectStyle(fusion));
    }

    static bool filterInstalled = false;
    if (!filterInstalled) {
        filterInstalled = true;
        app.installTranslator(new ChineseUiTranslator(&app));
        app.installEventFilter(new GlobalUiEventFilter(&app));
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

}  // namespace SaviorTheme
