#include "widgets/TopNavBar.h"
#include "widgets/IconFont.h"
#include "widgets/StatusPill.h"
#include "style/Theme.h"

#include <QAbstractButton>
#include <QActionGroup>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QEvent>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QResizeEvent>

namespace {
constexpr int kBarHeight = 40;
constexpr int kProfileComboWidth = 124;
constexpr int kProfileControlHeight = 26;
constexpr int kCaptionButtonWidth = 42;

// 矢量自绘窗口控制按钮，独立于 QPushButton 样式规则以保证任意 DPI 锐利清晰。
class WindowCaptionButton final : public QAbstractButton {
public:
    enum class Role { Minimize, Maximize, Close };

    explicit WindowCaptionButton(Role role, QWidget* parent = nullptr)
        : QAbstractButton(parent), m_role(role) {
        setFixedSize(kCaptionButtonWidth, kBarHeight);
        setFocusPolicy(Qt::NoFocus);
        setCursor(Qt::ArrowCursor);
        setAttribute(Qt::WA_Hover, true);
        updateToolTip();
    }

    void setMaximized(bool maximized) {
        if (m_maximized == maximized) return;
        m_maximized = maximized;
        updateToolTip();
        update();
    }

protected:
    void enterEvent(QEnterEvent* event) override {
        m_hovered = true;
        update();
        QAbstractButton::enterEvent(event);
    }

    void leaveEvent(QEvent* event) override {
        m_hovered = false;
        update();
        QAbstractButton::leaveEvent(event);
    }

    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        QColor bg(Qt::transparent);
        QColor fg(0xB5, 0xAF, 0xA3);
        if (m_role == Role::Close) {
            if (isDown()) {
                bg = QColor(0xA1, 0x22, 0x16);
                fg = QColor(0xFF, 0xFF, 0xFF);
            } else if (m_hovered) {
                bg = QColor(0xC4, 0x2B, 0x1C);
                fg = QColor(0xFF, 0xFF, 0xFF);
            }
        } else {
            if (isDown()) {
                bg = QColor(213, 181, 107, 42);
                fg = QColor(0xE9, 0xCD, 0x8A);
            } else if (m_hovered) {
                bg = QColor(213, 181, 107, 26);
                fg = QColor(0xF0, 0xED, 0xE6);
            }
        }

        if (bg.alpha() > 0) {
            p.fillRect(QRect(0, 0, width(), height() - 1), bg);
        }

        QPen pen(fg, 1.25, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        p.setPen(pen);
        p.setBrush(Qt::NoBrush);

        const qreal cx = width() * 0.5;
        const qreal cy = height() * 0.5;
        switch (m_role) {
        case Role::Minimize:
            p.drawLine(QPointF(cx - 5.0, cy), QPointF(cx + 5.0, cy));
            break;
        case Role::Maximize:
            if (m_maximized) {
                const QRectF front(cx - 4.5, cy - 2.5, 7.5, 7.5);
                p.drawRect(front);
                // 后层叠窗仅绘露出的右上 L 形边
                p.drawLine(QPointF(cx - 2.5, cy - 4.5), QPointF(cx + 5.0, cy - 4.5));
                p.drawLine(QPointF(cx + 5.0, cy - 4.5), QPointF(cx + 5.0, cy + 3.0));
                p.drawLine(QPointF(cx - 2.5, cy - 4.5), QPointF(cx - 2.5, cy - 2.5));
                p.drawLine(QPointF(cx + 3.0, cy + 3.0), QPointF(cx + 5.0, cy + 3.0));
            } else {
                p.drawRoundedRect(QRectF(cx - 4.5, cy - 4.5, 9.0, 9.0), 1.0, 1.0);
            }
            break;
        case Role::Close:
            p.drawLine(QPointF(cx - 4.5, cy - 4.5), QPointF(cx + 4.5, cy + 4.5));
            p.drawLine(QPointF(cx + 4.5, cy - 4.5), QPointF(cx - 4.5, cy + 4.5));
            break;
        }
    }

private:
    void updateToolTip() {
        switch (m_role) {
        case Role::Minimize:
            setToolTip(QString::fromUtf8(u8"最小化"));
            break;
        case Role::Maximize:
            setToolTip(m_maximized ? QString::fromUtf8(u8"还原") : QString::fromUtf8(u8"最大化"));
            break;
        case Role::Close:
            setToolTip(QString::fromUtf8(u8"关闭"));
            break;
        }
    }

    Role m_role;
    bool m_hovered = false;
    bool m_maximized = false;
};

// 自绘配置方案下拉按钮，避开 Qt QPushButton::menu-indicator 与 text-align:left 组合时吞掉左内边距的缺陷。
class ProfileDropdownButton final : public QPushButton {
public:
    explicit ProfileDropdownButton(QWidget* parent = nullptr)
        : QPushButton(parent),
          m_arrowNormal(QStringLiteral(":/assets/chevron-down.png")),
          m_arrowHover(QStringLiteral(":/assets/chevron-down-hover.png")),
          m_arrowDisabled(QStringLiteral(":/assets/chevron-down-disabled.png")) {
        setAttribute(Qt::WA_Hover, true);
    }

protected:
    void enterEvent(QEnterEvent* event) override {
        m_hovered = true;
        update();
        QPushButton::enterEvent(event);
    }

    void leaveEvent(QEvent* event) override {
        m_hovered = false;
        update();
        QPushButton::leaveEvent(event);
    }

    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        const bool enabled = isEnabled();
        const bool active = isDown() || (menu() && menu()->isVisible()) || property("feedback").toBool();
        const QColor bg = enabled ? QColor(0x14, 0x15, 0x19) : QColor(0x12, 0x13, 0x17);
        const QColor border = !enabled
            ? QColor(0x25, 0x25, 0x2A)
            : (active ? QColor(0xD5, 0xB5, 0x6B)
                      : (m_hovered ? QColor(0x5C, 0x4E, 0x30) : QColor(0x32, 0x31, 0x2B)));

        p.setBrush(bg);
        p.setPen(QPen(border, 1.0));
        p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 6.0, 6.0);

        const QColor textCol = enabled ? QColor(0xF0, 0xED, 0xE6) : QColor(0x6E, 0x69, 0x5F);
        p.setPen(textCol);
        p.setFont(font());
        const QRect textRect = rect().adjusted(10, 0, -26, 0);
        const QString shown = fontMetrics().elidedText(text(), Qt::ElideRight, textRect.width());
        p.drawText(textRect, Qt::AlignVCenter | Qt::AlignLeft, shown);

        const QPixmap& arrow = !enabled ? m_arrowDisabled : ((m_hovered || active) ? m_arrowHover : m_arrowNormal);
        if (!arrow.isNull()) {
            const qreal dpr = devicePixelRatioF();
            QPixmap scaled = arrow.scaled(QSize(qRound(11 * dpr), qRound(11 * dpr)),
                                          Qt::KeepAspectRatio, Qt::SmoothTransformation);
            scaled.setDevicePixelRatio(dpr);
            const int ax = width() - 10 - 11;
            const int ay = (height() - 11) / 2;
            p.drawPixmap(ax, ay, scaled);
        }
    }

private:
    QPixmap m_arrowNormal;
    QPixmap m_arrowHover;
    QPixmap m_arrowDisabled;
    bool m_hovered = false;
};
}

TopNavBar::TopNavBar(QWidget* parent) : QWidget(parent) {
    setObjectName("topNav");
    setAttribute(Qt::WA_StyledBackground, true);
    setFixedHeight(kBarHeight);

    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(12, 0, 0, 0);
    row->setSpacing(0);

    auto* mark = new QLabel(this);
    mark->setObjectName("brandMark");
    mark->setFixedSize(38, 38);
    mark->setAlignment(Qt::AlignCenter);
    const QPixmap logo(QStringLiteral(":/assets/savior_logo.png"));
    const qreal scale = devicePixelRatioF();
    QPixmap displayed = logo.scaled(QSize(qRound(38 * scale), qRound(38 * scale)),
                                   Qt::KeepAspectRatio, Qt::SmoothTransformation);
    displayed.setDevicePixelRatio(scale);
    mark->setPixmap(displayed);
    mark->setToolTip(QStringLiteral("Savior"));
    row->addWidget(mark);

    auto* word = new QLabel(QStringLiteral("SAVIOR"), this);
    word->setObjectName("brandWord");
    word->hide();
    row->addSpacing(8);
    row->addWidget(word);

    auto* divider = new QFrame(this);
    divider->setObjectName("navDivider");
    divider->setFixedSize(1, 16);
    row->addSpacing(12);
    row->addWidget(divider);
    row->addSpacing(6);

    m_group = new QButtonGroup(this);
    m_group->setExclusive(true);
    m_navRow = new QHBoxLayout;
    m_navRow->setContentsMargins(0, 0, 0, 0);
    m_navRow->setSpacing(0);
    row->addLayout(m_navRow);

    connect(m_group, &QButtonGroup::idClicked, this, &TopNavBar::primaryChanged);

    row->addStretch();

    {
        auto* profileIcon = new QLabel(this);
        profileIcon->setObjectName("profileIcon");
        profileIcon->setFixedSize(18, 18);
        profileIcon->setAlignment(Qt::AlignCenter);
        if (IconFont::available()) {
            profileIcon->setFont(IconFont::font(13));
            profileIcon->setText(QString(IconFont::glyph("layers-intersect")));
        }
        profileIcon->setToolTip(QString::fromUtf8(u8"全局配置方案：整套设置(采集/AI/硬件/瞄准)的快照"));
        row->addWidget(profileIcon);
        row->addSpacing(6);

        m_profileBtn = new ProfileDropdownButton(this);
        m_profileBtn->setObjectName("profileCombo");
        m_profileBtn->setFixedSize(kProfileComboWidth, kProfileControlHeight);
        m_profileBtn->setCursor(Qt::PointingHandCursor);
        m_profileTip = QString::fromUtf8(
            u8"选择即切换整套配置。开启自动保存时会先保存当前改动；关闭时请先点击「保存设置」或按 Ctrl+S 保留改动。");
        m_profileBtn->setToolTip(m_profileTip);

        m_profileListMenu = new SaviorTheme::DropdownMenu(m_profileBtn);
        m_profileListMenu->setMinimumWidth(kProfileComboWidth);
        connect(m_profileListMenu, &QMenu::aboutToShow, m_profileBtn, QOverload<>::of(&QWidget::update));
        connect(m_profileListMenu, &QMenu::aboutToHide, m_profileBtn, QOverload<>::of(&QWidget::update));
        m_profileActionGroup = new QActionGroup(m_profileListMenu);
        m_profileActionGroup->setExclusive(true);
        m_profileBtn->setMenu(m_profileListMenu);
        row->addWidget(m_profileBtn);
        row->addSpacing(4);

        m_profileMenuBtn = new QToolButton(this);
        m_profileMenuBtn->setObjectName("profileMenuBtn");
        m_profileMenuBtn->setFixedHeight(kProfileControlHeight);
        m_profileMenuBtn->setCursor(Qt::PointingHandCursor);
        m_profileMenuBtn->setPopupMode(QToolButton::InstantPopup);
        m_profileMenuBtn->setToolTip(QString::fromUtf8(u8"配置方案管理"));
        QIcon menuIcon;
        menuIcon.addFile(QStringLiteral(":/assets/dots-vertical.png"), QSize(16, 16), QIcon::Normal);
        menuIcon.addFile(QStringLiteral(":/assets/dots-vertical-hover.png"), QSize(16, 16), QIcon::Active);
        m_profileMenuBtn->setIcon(menuIcon);
        m_profileMenuBtn->setIconSize(QSize(16, 16));

        auto* menu = new SaviorTheme::DropdownMenu(m_profileMenuBtn);
        menu->addAction(QString::fromUtf8(u8"保存当前方案"), this,
                        [this] { emit profileSaveRequested(); });
        menu->addAction(QString::fromUtf8(u8"另存为..."), this,
                        [this] { emit profileSaveAsRequested(); });
        menu->addAction(QString::fromUtf8(u8"重命名..."), this,
                        [this] { emit profileRenameRequested(); });
        menu->addAction(QString::fromUtf8(u8"删除当前方案..."), this,
                        [this] { emit profileDeleteRequested(); });
        menu->addSeparator();
        m_autoProfileAction = menu->addAction(QString::fromUtf8(u8"按前台游戏进程自动切方案"));
        m_autoProfileAction->setCheckable(true);
        m_autoProfileAction->setToolTip(QString::fromUtf8(
            u8"开启后，当前台游戏进程名（如 cs2、r5apex）与方案名匹配时自动切换整套配置。"));
        connect(m_autoProfileAction, &QAction::toggled, this,
                &TopNavBar::autoProfileSwitchToggled);
        menu->addSeparator();
        menu->addAction(QString::fromUtf8(u8"刷新方案列表"), this,
                        [this] { emit profileRefreshRequested(); });
        menu->addAction(QString::fromUtf8(u8"打开方案目录"), this,
                        [this] { emit profileOpenDirRequested(); });
        m_profileMenuBtn->setMenu(menu);
        row->addWidget(m_profileMenuBtn);
    }

    row->addSpacing(10);

    m_status = new StatusPill(this);
    m_status->setStatus(QString::fromUtf8(u8"已停止"), StatusPill::Neutral);
    row->addWidget(m_status);
    row->addSpacing(10);

    m_autoSave = new QCheckBox(QStringLiteral("自动保存"),this);
    m_autoSave->setObjectName("configurationAutoSave");
    m_autoSave->setFixedHeight(kBarHeight);
    m_autoSave->setToolTip(QStringLiteral("关闭后参数仍实时生效，当前方案仅在点击「保存设置」或按 Ctrl+S 时写入。此开关对所有方案生效。"));
    connect(m_autoSave,&QCheckBox::toggled,this,&TopNavBar::autoSaveToggled);
    row->addWidget(m_autoSave);row->addSpacing(10);
    m_saveButton = new QPushButton(QString::fromUtf8(u8"保存设置"), this);
    m_saveButton->setObjectName("saveBtn");
    m_saveButton->setProperty("class", "primary");
    m_saveButton->setFixedHeight(kBarHeight);
    m_saveButton->setCursor(Qt::PointingHandCursor);
    m_saveButton->setToolTip(QString::fromUtf8(u8"保存当前设置（Ctrl+S）"));
    connect(m_saveButton, &QPushButton::clicked, this, &TopNavBar::saveClicked);
    row->addWidget(m_saveButton);

    row->addSpacing(8);
    auto* winDivider = new QFrame(this);
    winDivider->setObjectName("navDivider");
    winDivider->setFixedSize(1, 16);
    row->addWidget(winDivider);
    row->addSpacing(4);

    auto* minBtn = new WindowCaptionButton(WindowCaptionButton::Role::Minimize, this);
    auto* maxBtn = new WindowCaptionButton(WindowCaptionButton::Role::Maximize, this);
    auto* closeBtn = new WindowCaptionButton(WindowCaptionButton::Role::Close, this);
    m_minBtn = minBtn;
    m_maxBtn = maxBtn;
    m_closeBtn = closeBtn;
    connect(minBtn, &QAbstractButton::clicked, this, &TopNavBar::minimizeClicked);
    connect(maxBtn, &QAbstractButton::clicked, this, &TopNavBar::maximizeClicked);
    connect(closeBtn, &QAbstractButton::clicked, this, &TopNavBar::closeClicked);
    row->addWidget(minBtn);
    row->addWidget(maxBtn);
    row->addWidget(closeBtn);

    m_saveFeedbackTimer = new QTimer(this);
    m_saveFeedbackTimer->setSingleShot(true);
    connect(m_saveFeedbackTimer, &QTimer::timeout, this, [this] {
        m_saveButton->setText(QString::fromUtf8(u8"保存设置"));
        m_saveButton->setProperty("saved", false);
        m_saveButton->style()->unpolish(m_saveButton);
        m_saveButton->style()->polish(m_saveButton);
    });

    m_profileFeedbackTimer = new QTimer(this);
    m_profileFeedbackTimer->setSingleShot(true);
    connect(m_profileFeedbackTimer, &QTimer::timeout, this, [this] {
        m_profileBtn->setProperty("feedback", false);
        m_profileBtn->style()->unpolish(m_profileBtn);
        m_profileBtn->style()->polish(m_profileBtn);
        m_profileBtn->setToolTip(m_profileTip);
    });
}

void TopNavBar::resizeEvent(QResizeEvent* event){
    QWidget::resizeEvent(event);
    if(auto* word=findChild<QLabel*>("brandWord"))word->setVisible(width()>=1240);
    if(auto* icon=findChild<QLabel*>("profileIcon"))icon->setVisible(width()>=1240);
    m_status->setVisible(width()>=1140);
}

void TopNavBar::setWindowMaximized(bool maximized) {
    if (auto* btn = static_cast<WindowCaptionButton*>(m_maxBtn))
        btn->setMaximized(maximized);
}

bool TopNavBar::isDragRegion(const QPoint& pos) const {
    if (!rect().contains(pos))
        return false;
    QWidget* target = childAt(pos);
    while (target && target != this) {
        if (qobject_cast<QAbstractButton*>(target) ||
            qobject_cast<QComboBox*>(target)) {
            return false;
        }
        target = target->parentWidget();
    }
    return true;
}

void TopNavBar::setPrimaryItems(const QStringList& labels) {
    const auto buttons = m_group->buttons();
    for (auto* b : buttons) {
        m_group->removeButton(b);
        b->deleteLater();
    }

    for (int i = 0; i < labels.size(); ++i) {
        auto* btn = new QPushButton(labels[i], this);
        btn->setObjectName("primaryNavItem");
        btn->setCheckable(true);
        btn->setCursor(Qt::PointingHandCursor);
        btn->setFixedHeight(kBarHeight);
        m_group->addButton(btn, i);
        m_navRow->addWidget(btn);
    }

    if (!labels.isEmpty())
        setCurrentPrimary(0);
}

void TopNavBar::setAutoSaveEnabled(bool enabled) {
    QSignalBlocker blocker(m_autoSave);m_autoSave->setChecked(enabled);
}

void TopNavBar::setCurrentPrimary(int index) {
    if (auto* b = m_group->button(index))
        b->setChecked(true);
}

int TopNavBar::currentPrimary() const {
    return m_group->checkedId();
}

void TopNavBar::setSessionStatus(bool running, const QString& text) {
    m_status->setStatus(text, running ? StatusPill::Success : StatusPill::Neutral);
}

void TopNavBar::showSaveFeedback() {
    m_saveButton->setText(QString::fromUtf8(u8"已保存"));
    m_saveButton->setProperty("saved", true);
    m_saveButton->style()->unpolish(m_saveButton);
    m_saveButton->style()->polish(m_saveButton);

    m_saveFeedbackTimer->start(1200);
}

void TopNavBar::setProfiles(const QStringList& names, const QString& active) {
    if (m_profileFeedbackTimer->isActive())
        m_profileFeedbackTimer->stop();
    m_profileBtn->setProperty("feedback", false);
    m_profileBtn->style()->unpolish(m_profileBtn);
    m_profileBtn->style()->polish(m_profileBtn);

    m_profileListMenu->clear();
    for (const QString& name : names) {
        QAction* act = m_profileListMenu->addAction(name);
        act->setCheckable(true);
        act->setChecked(name == active);
        m_profileActionGroup->addAction(act);
        connect(act, &QAction::triggered, this, [this, name] {
            emit profileSwitchRequested(name);
        });
    }
    m_profileBtn->setProperty("activeName", active);
    m_profileBtn->setText(active);
    m_profileBtn->setEnabled(!names.isEmpty());
}

QString TopNavBar::currentProfile() const {
    return m_profileBtn->property("activeName").toString();
}

void TopNavBar::setProfileControlsEnabled(bool enabled) {
    m_profileBtn->setEnabled(enabled);
    m_profileMenuBtn->setEnabled(enabled);
}

void TopNavBar::showProfileFeedback(const QString& text) {
    m_profileBtn->setProperty("feedback", true);
    m_profileBtn->style()->unpolish(m_profileBtn);
    m_profileBtn->style()->polish(m_profileBtn);
    if (!text.isEmpty())
        m_profileBtn->setToolTip(text);
    m_profileFeedbackTimer->start(1400);
}

void TopNavBar::setAutoProfileSwitchEnabled(bool enabled) {
    if (!m_autoProfileAction) return;
    const QSignalBlocker blocker(m_autoProfileAction);
    m_autoProfileAction->setChecked(enabled);
}
