#include "widgets/CardWidget.h"
#include "widgets/IconFont.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QVariantAnimation>
#include <QVBoxLayout>

namespace {
constexpr char kAccent[] = "#D5B56B";

// 无布局裁剪容器：折叠动画期间隔离内容区子控件的最小高度约束，
// 防止父布局将多余高度分给标题栏导致折叠图标下跳。
class ContentClipWidget final : public QWidget {
public:
    explicit ContentClipWidget(QWidget* content, QWidget* parent = nullptr)
        : QWidget(parent), m_content(content) {
        m_content->setParent(this);
        m_content->installEventFilter(this);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    }

    void beginAnimation(int height, int contentHeight) {
        m_animating = true;
        m_animHeight = qMax(0, height);
        m_animContentHeight = qMax(m_animHeight, contentHeight);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        setFixedHeight(m_animHeight);
        syncContentGeometry();
    }

    void setAnimatedHeight(int height) {
        m_animHeight = qMax(0, height);
        setFixedHeight(m_animHeight);
        syncContentGeometry();
    }

    void endAnimation(bool collapsed) {
        m_animating = false;
        if (collapsed) {
            hide();
        } else {
            setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
            setMinimumHeight(0);
            setMaximumHeight(QWIDGETSIZE_MAX);
            syncContentGeometry();
            updateGeometry();
        }
    }

    int naturalHeight() const {
        if (!m_content)
            return 0;
        int w = width();
        if (w <= 0 && parentWidget())
            w = parentWidget()->contentsRect().width();
        if (w <= 0)
            w = m_content->sizeHint().width();
        int h = qMax(m_content->sizeHint().height(), m_content->minimumSizeHint().height());
        if (m_content->hasHeightForWidth() && w > 0) {
            const int hfw = m_content->heightForWidth(w);
            if (hfw > h)
                h = hfw;
        }
        return qMax(0, h);
    }

    bool hasHeightForWidth() const override {
        return !m_animating && m_content && m_content->hasHeightForWidth();
    }

    int heightForWidth(int w) const override {
        if (m_animating)
            return m_animHeight;
        return m_content ? m_content->heightForWidth(w) : -1;
    }

    QSize sizeHint() const override {
        const QSize sh = m_content ? m_content->sizeHint() : QSize(0, 0);
        if (m_animating)
            return QSize(sh.width(), m_animHeight);
        return QSize(sh.width(), naturalHeight());
    }

    QSize minimumSizeHint() const override {
        if (m_animating)
            return QSize(0, 0);
        return m_content ? m_content->minimumSizeHint() : QSize(0, 0);
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QWidget::resizeEvent(event);
        syncContentGeometry();
    }

    bool eventFilter(QObject* watched, QEvent* event) override {
        if (watched == m_content && event->type() == QEvent::LayoutRequest && !m_animating) {
            updateGeometry();
            syncContentGeometry();
        }
        return QWidget::eventFilter(watched, event);
    }

private:
    void syncContentGeometry() {
        if (!m_content)
            return;
        const int w = width();
        const int h = m_animating ? qMax(height(), m_animContentHeight) : height();
        m_content->setGeometry(0, 0, w, h);
    }

    QWidget* m_content{};
    bool m_animating = false;
    int m_animHeight = 0;
    int m_animContentHeight = 0;
};
}

CardWidget::CardWidget(const QString& title, QWidget* parent)
    : QWidget(parent) {
    init(title, QString());
}

CardWidget::CardWidget(const QString& title, const QString& iconName, QWidget* parent)
    : QWidget(parent) {
    init(title, iconName);
}

void CardWidget::init(const QString& title, const QString& iconName) {
    setObjectName("card");
    setAttribute(Qt::WA_StyledBackground, true);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);

    auto* outerLayout = new QVBoxLayout(this);
    outerLayout->setContentsMargins(0, 0, 0, 0);
    outerLayout->setSpacing(0);
    outerLayout->setAlignment(Qt::AlignTop);

    m_headerWidget = new QWidget(this);
    m_headerWidget->setObjectName("cardHeader");
    m_headerWidget->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    m_headerLayout = new QHBoxLayout(m_headerWidget);
    m_headerLayout->setContentsMargins(18, 14, 18, 12);
    m_headerLayout->setSpacing(8);

    m_iconLabel = new QLabel(m_headerWidget);
    m_iconLabel->hide();
    m_headerLayout->addWidget(m_iconLabel, 0, Qt::AlignVCenter);

    m_titleLabel = new QLabel(title, m_headerWidget);
    m_titleLabel->setObjectName("cardTitle");
    QFont titleFont = m_titleLabel->font();
    titleFont.setWeight(QFont::DemiBold);
    m_titleLabel->setFont(titleFont);
    m_headerLayout->addWidget(m_titleLabel, 0, Qt::AlignVCenter);

    m_headerLayout->addStretch();

    m_chevron = new QLabel(m_headerWidget);
    m_chevron->setObjectName("cardChevron");
    m_chevron->setFixedSize(20, 20);
    m_chevron->setAlignment(Qt::AlignCenter);
    m_chevron->hide();
    m_headerLayout->addWidget(m_chevron, 0, Qt::AlignVCenter);

    m_contentWidget = new QWidget(this);
    m_contentLayout = new QVBoxLayout(m_contentWidget);
    m_contentLayout->setContentsMargins(18, 8, 18, 16);
    m_contentLayout->setSpacing(12);
    m_contentClip = new ContentClipWidget(m_contentWidget, this);

    outerLayout->addWidget(m_headerWidget, 0, Qt::AlignTop);
    outerLayout->addWidget(m_contentClip, 0, Qt::AlignTop);

    if (!iconName.isEmpty())
        setIcon(iconName);
}

void CardWidget::setIcon(const QString& iconName) {
    if (!IconFont::available()) {
        m_iconLabel->hide();
        return;
    }
    m_iconLabel->setText(QString(IconFont::glyph(iconName)));
    m_iconLabel->setFixedWidth(20);
    m_iconLabel->setStyleSheet(
        QString("font-family:\"tabler-icons\"; font-size:16px; color:%1;").arg(kAccent));
    m_iconLabel->show();
}

QVBoxLayout* CardWidget::contentLayout() const {
    return m_contentLayout;
}

void CardWidget::updateChevron() {
    m_chevron->setPixmap(IconFont::pixmap(
        m_collapsed ? QStringLiteral("chevron-right") : QStringLiteral("chevron-down"),
        16, QStringLiteral("#9C9689")));
}

void CardWidget::setCollapsible(bool collapsible) {
    m_collapsible = collapsible;
    m_chevron->setVisible(collapsible);

    if (collapsible) {
        updateChevron();
        m_headerWidget->setCursor(Qt::PointingHandCursor);
        m_headerWidget->installEventFilter(this);
    } else {
        m_headerWidget->setCursor(Qt::ArrowCursor);
        m_headerWidget->removeEventFilter(this);
    }
}

void CardWidget::setCollapsed(bool collapsed) {
    if (m_contentAnimation) {
        m_contentAnimation->stop();
        m_contentAnimation->deleteLater();
        m_contentAnimation = nullptr;
    }

    m_collapsed = collapsed;
    auto* clip = static_cast<ContentClipWidget*>(m_contentClip);
    if (m_collapsed) {
        clip->setAnimatedHeight(0);
        clip->endAnimation(true);
    } else {
        clip->show();
        clip->endAnimation(false);
    }
    m_headerWidget->setMinimumHeight(0);
    m_headerWidget->setMaximumHeight(QWIDGETSIZE_MAX);

    if (m_collapsible)
        updateChevron();
}

bool CardWidget::eventFilter(QObject* watched, QEvent* event) {
    if (watched == m_headerWidget && m_collapsible
        && event->type() == QEvent::MouseButtonPress) {
        toggleCollapsed();
        return true;
    }
    return QWidget::eventFilter(watched, event);
}

void CardWidget::toggleCollapsed() {
    auto* clip = static_cast<ContentClipWidget*>(m_contentClip);
    const bool wasAnimating = (m_contentAnimation != nullptr);
    if (m_contentAnimation) {
        m_contentAnimation->stop();
        m_contentAnimation->deleteLater();
        m_contentAnimation = nullptr;
    }

    m_collapsed = !m_collapsed;
    updateChevron();

    const int naturalHeight = clip->naturalHeight();
    const int startHeight = m_collapsed
        ? (wasAnimating ? clip->height() : qMax(naturalHeight, clip->height()))
        : (wasAnimating ? clip->height() : 0);
    const int endHeight = m_collapsed ? 0 : naturalHeight;

    const int headerHeight = qMax(m_headerWidget->height(), m_headerWidget->sizeHint().height());
    if (headerHeight > 0)
        m_headerWidget->setFixedHeight(headerHeight);

    clip->beginAnimation(startHeight, naturalHeight);
    if (!m_collapsed)
        clip->show();

    auto* animation = new QVariantAnimation(this);
    m_contentAnimation = animation;
    animation->setDuration(170);
    animation->setStartValue(startHeight);
    animation->setEndValue(endHeight);
    animation->setEasingCurve(QEasingCurve::OutCubic);
    connect(animation, &QVariantAnimation::valueChanged, this, [clip](const QVariant& value) {
        clip->setAnimatedHeight(value.toInt());
    });
    connect(animation, &QVariantAnimation::finished, this, [this, clip, animation] {
        if (m_contentAnimation != animation)
            return;
        m_contentAnimation = nullptr;
        clip->endAnimation(m_collapsed);
        m_headerWidget->setMinimumHeight(0);
        m_headerWidget->setMaximumHeight(QWIDGETSIZE_MAX);
        animation->deleteLater();
    });
    animation->start();
}
