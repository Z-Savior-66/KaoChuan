#include "widgets/TopNavBar.h"
#include "widgets/IconFont.h"
#include "widgets/StatusPill.h"

#include <QButtonGroup>
#include <QComboBox>
#include <QCheckBox>
#include <QEvent>
#include <QFrame>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QMenu>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QSignalBlocker>
#include <QStyle>
#include <QTimer>
#include <QToolButton>
#include <QResizeEvent>

namespace {
constexpr int kBarHeight = 56;
constexpr int kProfileComboWidth = 124;
}

TopNavBar::TopNavBar(QWidget* parent) : QWidget(parent) {
    setObjectName("topNav");
    setAttribute(Qt::WA_StyledBackground, true);
    setFixedHeight(kBarHeight);

    auto* row = new QHBoxLayout(this);
    row->setContentsMargins(12, 0, 12, 0);
    row->setSpacing(0);

    auto* mark = new QLabel(this);
    mark->setObjectName("brandMark");
    mark->setFixedSize(36, 36);
    mark->setAlignment(Qt::AlignCenter);
    const QPixmap logo(QStringLiteral(":/assets/apotheosis_logo.png"));
    const qreal scale = devicePixelRatioF();
    QPixmap displayed = logo.scaled(QSize(qRound(34 * scale), qRound(34 * scale)),
                                   Qt::KeepAspectRatio, Qt::SmoothTransformation);
    displayed.setDevicePixelRatio(scale);
    mark->setPixmap(displayed);
    mark->setToolTip(QStringLiteral("Apotheosis"));
    row->addWidget(mark);

    auto* word = new QLabel(QStringLiteral("APOTHEOSIS"), this);
    word->setObjectName("brandWord");
    word->hide();
    row->addSpacing(9);
    row->addWidget(word);

    auto* divider = new QFrame(this);
    divider->setObjectName("navDivider");
    divider->setFixedSize(1, 20);
    row->addSpacing(14);
    row->addWidget(divider);
    row->addSpacing(8);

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

        m_profileCombo = new QComboBox(this);
        m_profileCombo->setObjectName("profileCombo");
        m_profileCombo->setFixedWidth(kProfileComboWidth);
        m_profileCombo->setCursor(Qt::PointingHandCursor);
        m_profileTip = QString::fromUtf8(
            u8"选择即切换整套配置。开启自动保存时会先保存当前改动；关闭时请先点击「保存设置」或按 Ctrl+S 保留改动。");
        m_profileCombo->setToolTip(m_profileTip);
        connect(m_profileCombo, QOverload<int>::of(&QComboBox::activated),
                this, [this](int index) {
            if (index < 0) return;
            emit profileSwitchRequested(m_profileCombo->itemText(index));
        });
        row->addWidget(m_profileCombo);

        m_profileMenuBtn = new QToolButton(this);
        m_profileMenuBtn->setObjectName("profileMenuBtn");
        m_profileMenuBtn->setCursor(Qt::PointingHandCursor);
        m_profileMenuBtn->setPopupMode(QToolButton::InstantPopup);
        m_profileMenuBtn->setToolTip(QString::fromUtf8(u8"配置方案管理"));
        QIcon menuIcon;
        menuIcon.addFile(QStringLiteral(":/assets/dots-vertical.png"), QSize(16, 16), QIcon::Normal);
        menuIcon.addFile(QStringLiteral(":/assets/dots-vertical-hover.png"), QSize(16, 16), QIcon::Active);
        m_profileMenuBtn->setIcon(menuIcon);
        m_profileMenuBtn->setIconSize(QSize(16, 16));

        // 实时同步方案管理按钮与左侧下拉框高度，消除 QToolButton 与 QComboBox 样式度量差异。
        class ProfileBtnHeightSync final : public QObject {
        public:
            ProfileBtnHeightSync(QToolButton* btn, QComboBox* combo)
                : QObject(btn), m_btn(btn), m_combo(combo) {
                sync();
            }
            void sync() const {
                if (!m_btn || !m_combo) return;
                const int h = m_combo->isVisible() ? m_combo->height() : m_combo->sizeHint().height();
                if (h > 0 && (m_btn->minimumHeight() != h || m_btn->maximumHeight() != h))
                    m_btn->setFixedHeight(h);
            }
        protected:
            bool eventFilter(QObject* watched, QEvent* event) override {
                if (watched == m_combo) {
                    switch (event->type()) {
                    case QEvent::Resize:
                    case QEvent::Show:
                    case QEvent::Polish:
                    case QEvent::StyleChange:
                    case QEvent::FontChange:
                        sync();
                        break;
                    default:
                        break;
                    }
                }
                return QObject::eventFilter(watched, event);
            }
        private:
            QPointer<QToolButton> m_btn;
            QPointer<QComboBox> m_combo;
        };
        m_profileCombo->installEventFilter(new ProfileBtnHeightSync(m_profileMenuBtn, m_profileCombo));

        auto* menu = new QMenu(m_profileMenuBtn);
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
    m_autoSave->setToolTip(QStringLiteral("关闭后参数仍实时生效，当前方案仅在点击「保存设置」或按 Ctrl+S 时写入。此开关对所有方案生效。"));
    connect(m_autoSave,&QCheckBox::toggled,this,&TopNavBar::autoSaveToggled);
    row->addWidget(m_autoSave);row->addSpacing(10);
    m_saveButton = new QPushButton(QString::fromUtf8(u8"保存设置"), this);
    m_saveButton->setObjectName("saveBtn");
    m_saveButton->setProperty("class", "primary");
    m_saveButton->setCursor(Qt::PointingHandCursor);
    m_saveButton->setToolTip(QString::fromUtf8(u8"保存当前设置（Ctrl+S）"));
    connect(m_saveButton, &QPushButton::clicked, this, &TopNavBar::saveClicked);
    row->addWidget(m_saveButton);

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
        m_profileCombo->setProperty("feedback", false);
        m_profileCombo->style()->unpolish(m_profileCombo);
        m_profileCombo->style()->polish(m_profileCombo);
        m_profileCombo->setToolTip(m_profileTip);
    });
}

void TopNavBar::resizeEvent(QResizeEvent* event){
    QWidget::resizeEvent(event);
    if(auto* word=findChild<QLabel*>("brandWord"))word->setVisible(width()>=1160);
    if(auto* icon=findChild<QLabel*>("profileIcon"))icon->setVisible(width()>=1160);
    m_status->setVisible(width()>=1040);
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
    m_profileCombo->setProperty("feedback", false);
    m_profileCombo->style()->unpolish(m_profileCombo);
    m_profileCombo->style()->polish(m_profileCombo);

    QSignalBlocker blocker(m_profileCombo);
    m_profileCombo->clear();
    m_profileCombo->addItems(names);
    m_profileCombo->setProperty("activeName", active);
    const int index = names.indexOf(active);
    m_profileCombo->setCurrentIndex(index);
    m_profileCombo->setEnabled(!names.isEmpty());
}

QString TopNavBar::currentProfile() const {
    return m_profileCombo->property("activeName").toString();
}

void TopNavBar::setProfileControlsEnabled(bool enabled) {
    m_profileCombo->setEnabled(enabled);
    m_profileMenuBtn->setEnabled(enabled);
}

void TopNavBar::showProfileFeedback(const QString& text) {
    m_profileCombo->setProperty("feedback", true);
    m_profileCombo->style()->unpolish(m_profileCombo);
    m_profileCombo->style()->polish(m_profileCombo);
    if (!text.isEmpty())
        m_profileCombo->setToolTip(text);
    m_profileFeedbackTimer->start(1400);
}

void TopNavBar::setAutoProfileSwitchEnabled(bool enabled) {
    if (!m_autoProfileAction) return;
    const QSignalBlocker blocker(m_autoProfileAction);
    m_autoProfileAction->setChecked(enabled);
}
