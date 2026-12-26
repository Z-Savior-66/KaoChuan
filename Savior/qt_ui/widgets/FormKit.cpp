#include "widgets/FormKit.h"
#include "widgets/HoverHelp.h"
#include "widgets/ToggleSwitch.h"

#include <QDoubleSpinBox>
#include <QEvent>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QPointer>
#include <QPushButton>
#include <QSlider>
#include <QSpinBox>
#include <QStyle>
#include <QWidget>
#include <QResizeEvent>

#include <algorithm>
#include <cmath>

namespace {

constexpr int kLabelWidth = 88;
constexpr int kValueWidth = 90;

class FieldRow final:public QWidget {
public:
    QLabel* label=nullptr;
    void alignLabel(){if(label){const int desired=std::clamp(int(width()*.32),88,152);if(label->width()!=desired)label->setFixedWidth(desired);}}
protected:
    void resizeEvent(QResizeEvent* event)override{QWidget::resizeEvent(event);alignLabel();}
};

QLabel* makeLabel(const QString& text) {
    auto* l = new QLabel(text);
    l->setProperty("class", "secondary");
    l->setFixedWidth(kLabelWidth);
    return l;
}

QWidget* makeRow(QHBoxLayout*& layoutOut) {
    auto* row = new QWidget;
    auto* h = new QHBoxLayout(row);
    h->setContentsMargins(0, 0, 0, 0);
    h->setSpacing(12);
    layoutOut = h;
    return row;
}

}

namespace FormKit {

QWidget* sliderRow(const QString& label, int min, int max, int value,
                   QSlider*& sliderOut, QSpinBox*& spinOut,
                   const QString& suffix) {
    QHBoxLayout* h = nullptr;
    QWidget* row = makeRow(h);

    auto* slider = new QSlider(Qt::Horizontal);
    slider->setRange(min, max);
    slider->setValue(value);

    auto* spin = new QSpinBox;
    spin->setObjectName("valueSpin");
    spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
    spin->setRange(min, max);
    spin->setValue(value);
    spin->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    spin->setFixedWidth(kValueWidth);
    if (!suffix.isEmpty())
        spin->setSuffix(suffix);

    QObject::connect(slider, &QSlider::valueChanged, spin, [spin](int v) {
        spin->setValue(v);
    });
    QObject::connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), slider, [slider](int v) {
        QSignalBlocker b(slider);
        slider->setValue(v);
    });

    h->addWidget(makeLabel(label));
    h->addWidget(slider, 1);
    h->addWidget(spin);

    sliderOut = slider;
    spinOut = spin;
    return row;
}

QWidget* sliderRowD(const QString& label, double min, double max, double value,
                    double step, int decimals,
                    QSlider*& sliderOut, QDoubleSpinBox*& spinOut,
                    const QString& suffix) {
    QHBoxLayout* h = nullptr;
    QWidget* row = makeRow(h);

    const int steps = static_cast<int>(std::lround((max - min) / step));

    auto* slider = new QSlider(Qt::Horizontal);
    slider->setRange(0, steps);
    slider->setValue(static_cast<int>(std::lround((value - min) / step)));

    auto* spin = new QDoubleSpinBox;
    spin->setObjectName("valueSpin");
    spin->setButtonSymbols(QAbstractSpinBox::NoButtons);
    spin->setRange(min, max);
    spin->setSingleStep(step);
    spin->setDecimals(decimals);
    spin->setValue(value);
    spin->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    spin->setFixedWidth(kValueWidth);
    if (!suffix.isEmpty())
        spin->setSuffix(suffix);

    QObject::connect(slider, &QSlider::valueChanged, spin, [spin, min, step](int v) {
        spin->setValue(min + v * step);
    });
    QObject::connect(spin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), slider,
                     [slider, min, step](double v) {
        QSignalBlocker b(slider);
        slider->setValue(static_cast<int>(std::lround((v - min) / step)));
    });

    h->addWidget(makeLabel(label));
    h->addWidget(slider, 1);
    h->addWidget(spin);

    sliderOut = slider;
    spinOut = spin;
    return row;
}

QWidget* fieldRow(const QString& label, QWidget* control) {
    hover_help::fill(control,label);
    auto* row=new FieldRow;
    auto* h=new QHBoxLayout(row);h->setContentsMargins(0,0,0,0);h->setSpacing(12);
    auto* text = new QLabel(label);row->label=text;
    text->setProperty("class", "secondary");
    text->setProperty("formFieldLabel", true);
    text->setWordWrap(true);
    text->setToolTip(control->toolTip());
    text->setFixedWidth(152);
    h->addWidget(text);
    if (control->sizePolicy().horizontalPolicy() == QSizePolicy::Fixed) {
        h->addWidget(control);
        h->addStretch();
    } else {
        h->addWidget(control, 1);
    }
    return row;
}

void fitFieldLabels(QWidget* container) {
    for(auto* label:container->findChildren<QLabel*>()) {
        if(!label->property("formFieldLabel").toBool())continue;
        if(auto* row=dynamic_cast<FieldRow*>(label->parentWidget()))row->alignLabel();
    }
}

QWidget* toggleRow(const QString& label, bool checked, ToggleSwitch*& toggleOut) {
    QHBoxLayout* h = nullptr;
    QWidget* row = makeRow(h);

    auto* l = new QLabel(label);
    l->setProperty("class", "secondary");
    auto* toggle = new ToggleSwitch;
    toggle->setChecked(checked);

    h->addWidget(l);
    h->addStretch();
    h->addWidget(toggle);

    toggleOut = toggle;
    return row;
}

void matchInputHeight(QPushButton* button, QWidget* input, bool square) {
    if (!button || !input)
        return;

    button->setProperty("class", square ? QStringLiteral("iconAction") : QStringLiteral("browse"));
    if (QStyle* st = button->style()) {
        st->unpolish(button);
        st->polish(button);
    }

    class HeightSyncFilter final : public QObject {
    public:
        HeightSyncFilter(QPushButton* btn, QWidget* target, bool keepSquare)
            : QObject(btn), m_button(btn), m_input(target), m_square(keepSquare) {
            sync();
        }

        void sync() const {
            if (!m_button || !m_input)
                return;
            const int h = m_input->isVisible()
                ? m_input->height()
                : m_input->sizeHint().height();
            if (h <= 0)
                return;
            if (m_square) {
                if (m_button->minimumWidth() != h || m_button->maximumWidth() != h ||
                    m_button->minimumHeight() != h || m_button->maximumHeight() != h)
                    m_button->setFixedSize(h, h);
            } else if (m_button->minimumHeight() != h || m_button->maximumHeight() != h) {
                m_button->setFixedHeight(h);
            }
        }

    protected:
        bool eventFilter(QObject* watched, QEvent* event) override {
            if (watched == m_input) {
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
        QPointer<QPushButton> m_button;
        QPointer<QWidget> m_input;
        bool m_square = false;
    };

    input->installEventFilter(new HeightSyncFilter(button, input, square));
}

}
