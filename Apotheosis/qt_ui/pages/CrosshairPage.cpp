#include "pages/CrosshairPage.h"
#include "config/ConfigManager.h"
#include "widgets/CardWidget.h"
#include "widgets/FormKit.h"
#include "widgets/ReticleTemplatePanel.h"

#include "capture/capture.h"
#include "crosshair/color_picker.h"

#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <QHideEvent>
#include <QImage>
#include <QPixmap>

#include <algorithm>

#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QStringList>
#include <QSpinBox>

#include <QTimer>
#include <QVBoxLayout>

namespace {

struct PresetDef {
    const char* label;
    QString nameA;
    int hLoA, hHiA, sLoA, sHiA, vLoA, vHiA;
    bool hasB;
    QString nameB;
    int hLoB, hHiB, sLoB, sHiB, vLoB, vHiB;
};

const PresetDef kPresets[] = {
    { "红色（双区间）", "Red-Low", 0, 10, 120, 255, 120, 255, true, "Red-High", 160, 179, 120, 255, 120, 255 },
    { "绿色（荧光/鲜绿）", "Green", 40, 85, 100, 255, 100, 255, false, "", 0, 0, 0, 0, 0, 0 },
    { "青色（浅蓝/天青）", "Cyan", 85, 100, 90, 255, 100, 255, false, "", 0, 0, 0, 0, 0, 0 },
    { "紫色（粉紫/亮紫）", "Purple", 125, 155, 90, 255, 100, 255, false, "", 0, 0, 0, 0, 0, 0 },
    { "黄色（明黄/金黄）", "Yellow", 20, 35, 120, 255, 120, 255, false, "", 0, 0, 0, 0, 0, 0 },
    { "白色（热成像长刻度）", "White", 0, 179, 0, 35, 200, 255, false, "", 0, 0, 0, 0, 0, 0 },
    { "黑色（高对比刻度）", "Black", 0, 179, 0, 255, 0, 100, false, "", 0, 0, 0, 0, 0, 0 },
};
constexpr int kPresetCount = sizeof(kPresets) / sizeof(kPresets[0]);

QColor computePreviewColor(int hLo, int hHi, int sLo, int sHi, int vLo, int vHi) {
    if (hLo == 0 && hHi == 179 && sLo == 0 && sHi == 255 && vLo == 0 && vHi <= 100)
        return QColor(50, 50, 50);
    int midH = (hLo + hHi) / 2;
    int midS = (sLo + sHi) / 2;
    int midV = (vLo + vHi) / 2;
    int hDeg = std::clamp(midH * 2, 0, 359);
    int sVal = std::clamp(midS, 0, 255);
    int vVal = std::clamp(midV, 0, 255);
    return QColor::fromHsv(hDeg, sVal, vVal);
}

}

CrosshairPage::CrosshairPage(QWidget* parent, bool laserMode)
    : CrosshairPage(laserMode ? Mode::Laser : Mode::Color, parent) {}

CrosshairPage::CrosshairPage(Mode mode, QWidget* parent)
    : QWidget(parent), m_mode(mode), m_laserMode(mode == Mode::Laser) {
    auto* outerLayout = new QVBoxLayout(this);
    outerLayout->setContentsMargins(0, 0, 0, 0);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    outerLayout->addWidget(scroll);

    auto* content = new QWidget;
    auto* layout = new QVBoxLayout(content);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(14);
    scroll->setWidget(content);

    auto& cfg = ConfigManager::instance();
    if (!m_laserMode) {
        auto* bindingCard = new CardWidget(
            m_mode == Mode::ClassCrosshair ? QStringLiteral("热键类别替代参数") : QStringLiteral("热键准星参数"),
            QStringLiteral("keyboard"));
        m_binding = new QComboBox;
        m_binding->setObjectName("crosshairBoundHotkey");
        bindingCard->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("当前编辑热键"), m_binding));
        if (m_mode == Mode::Color) {
            m_colorModeHint = new QLabel(bindingCard);
            m_colorModeHint->setWordWrap(true);
            m_colorModeHint->setStyleSheet(QStringLiteral("color:#ABA697; font-size:12px;"));
            m_colorModeHint->hide();
            bindingCard->contentLayout()->addWidget(m_colorModeHint);
        }
        m_emptyBinding = new QLabel(
            m_mode == Mode::ClassCrosshair
                ? QStringLiteral("请在「瞄准设置 → 瞄点偏移」为热键选择「类别替代」。")
                : QStringLiteral("请在「瞄准设置 → 瞄点偏移」为热键选择「准星找色」或「类别替代」。"));
        m_emptyBinding->setWordWrap(true);
        bindingCard->contentLayout()->addWidget(m_emptyBinding);
        layout->addWidget(bindingCard);
        connect(m_binding, &QComboBox::currentIndexChanged, this, [this](int row) {
            if (row < 0) return;
            finishPicking();
            clearLabSamples();
            ConfigManager::instance().setCrosshairEditHotkey(m_binding->itemData(row).toInt());
        });
        m_parameters = new QWidget;
        layout->addWidget(m_parameters);
        layout->addStretch();
        auto* paramLayout = new QVBoxLayout(m_parameters);
        paramLayout->setContentsMargins(0, 0, 0, 0);
        paramLayout->setSpacing(14);

        if (m_mode == Mode::ClassCrosshair) {
            auto* classCard = new CardWidget(QStringLiteral("类别替代（模型准星）"), QStringLiteral("target"));
            m_classCard = classCard;
            m_classCombo = new QComboBox(classCard);
            m_classCombo->setObjectName("crosshairClassId");
            m_classCombo->setToolTip(QStringLiteral("指定模型中用于识别准星的类别。启用类别替代时会自动保留该类别用于准星定位，不会将其作为瞄准或自动扳机目标。"));
            classCard->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("模型准星类别"), m_classCombo));
            connect(m_classCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int row) {
                if (row < 0) return;
                ConfigManager::instance().setCrosshairClassId(m_classCombo->itemData(row).toInt());
            });

            m_classOffsetX = new QDoubleSpinBox(classCard);
            m_classOffsetX->setObjectName("crosshairClassOffsetX");
            m_classOffsetX->setRange(-512.0, 512.0);
            m_classOffsetX->setDecimals(2);
            m_classOffsetX->setSingleStep(0.5);
            m_classOffsetX->setSuffix(QStringLiteral(" px"));
            m_classOffsetX->setToolTip(QStringLiteral("相对模型准星框中心的水平偏移（检测画面像素，正数向右、负数向左）。修改后可在预览框实时查看调整后的准星位置。"));
            classCard->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("准星 X 偏移（正数向右）"), m_classOffsetX));
            connect(m_classOffsetX, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
                    [](double v) { ConfigManager::instance().setCrosshairClassOffsetX(v); });

            m_classOffsetY = new QDoubleSpinBox(classCard);
            m_classOffsetY->setObjectName("crosshairClassOffsetY");
            m_classOffsetY->setRange(-512.0, 512.0);
            m_classOffsetY->setDecimals(2);
            m_classOffsetY->setSingleStep(0.5);
            m_classOffsetY->setSuffix(QStringLiteral(" px"));
            m_classOffsetY->setToolTip(QStringLiteral("相对模型准星框中心的垂直偏移（检测画面像素，正数向下、负数向上）。修改后可在预览框实时查看调整后的准星位置。"));
            classCard->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("准星 Y 偏移（正数向下）"), m_classOffsetY));
            connect(m_classOffsetY, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
                    [](double v) { ConfigManager::instance().setCrosshairClassOffsetY(v); });

            m_classMinConf = new QDoubleSpinBox(classCard);
            m_classMinConf->setObjectName("crosshairClassMinConf");
            m_classMinConf->setRange(0.0, 1.0);
            m_classMinConf->setDecimals(2);
            m_classMinConf->setSingleStep(0.05);
            m_classMinConf->setSpecialValueText(QStringLiteral("跟随全局"));
            m_classMinConf->setToolTip(QStringLiteral("仅对准星类别生效的最低置信度门槛；设为 0 时跟随全局置信度阈值。可低于全局阈值而不会引入其他类别的误检框。"));
            classCard->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("准星类别置信度"), m_classMinConf));
            connect(m_classMinConf, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
                    [](double v) { ConfigManager::instance().setCrosshairClassMinConf(v); });

            m_classFovW = new QSpinBox(classCard);
            m_classFovW->setObjectName("crosshairClassFovW");
            m_classFovW->setRange(0, 4096);
            m_classFovW->setSingleStep(10);
            m_classFovW->setSuffix(QStringLiteral(" px"));
            m_classFovW->setSpecialValueText(QStringLiteral("全图"));
            m_classFovW->setToolTip(QStringLiteral("类别替代准星识别 FOV 宽度（以画面中心为中点）。0 表示不限宽度（全图）；设正值后仅接受该矩形内的准星框，并在预览框标出。"));
            classCard->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("准星识别 FOV 宽"), m_classFovW));
            connect(m_classFovW, QOverload<int>::of(&QSpinBox::valueChanged), this,
                    [](int v) { ConfigManager::instance().setCrosshairClassFovW(v); });

            m_classFovH = new QSpinBox(classCard);
            m_classFovH->setObjectName("crosshairClassFovH");
            m_classFovH->setRange(0, 4096);
            m_classFovH->setSingleStep(10);
            m_classFovH->setSuffix(QStringLiteral(" px"));
            m_classFovH->setSpecialValueText(QStringLiteral("全图"));
            m_classFovH->setToolTip(QStringLiteral("类别替代准星识别 FOV 高度（以画面中心为中点）。0 表示不限高度（全图）；设正值后仅接受该矩形内的准星框，并在预览框标出。"));
            classCard->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("准星识别 FOV 高"), m_classFovH));
            connect(m_classFovH, QOverload<int>::of(&QSpinBox::valueChanged), this,
                    [](int v) { ConfigManager::instance().setCrosshairClassFovH(v); });

            m_classColorEnhance = new QCheckBox(QStringLiteral("启用准星找色增强（类别为主，找色为辅）"), classCard);
            m_classColorEnhance->setObjectName("crosshairClassColorEnhance");
            m_classColorEnhance->setToolTip(QStringLiteral("勾选后以模型类别替代为主、同步开启左侧「准星找色」作为辅助：① 两者位置一致时用找色亚像素质心微调消抖；② 模型偶发漏检时用合理范围内的找色结果平滑兜底；③ 背景出现误色块时以模型框为准自动屏蔽误色。"));
            classCard->contentLayout()->addWidget(m_classColorEnhance);
            connect(m_classColorEnhance, &QCheckBox::toggled, this, [this](bool v) {
                ConfigManager::instance().setCrosshairClassColorEnhance(v);
                if (m_openColorPageBtn) m_openColorPageBtn->setVisible(v);
                if (m_classEnhanceHint) {
                    m_classEnhanceHint->setText(v
                        ? QStringLiteral("已开启找色增强：以模型准星框为主锚点，请在左侧「准星找色」页为该热键配置取样区域与颜色，即可提供亚像素微调与漏检兜底。")
                        : QStringLiteral("仅使用模型类别替代画面中心（不占用找色开销）；勾选上方增强后，可在左侧「准星找色」页配置辅助找色参数进行主辅融合。"));
                }
            });

            m_classEnhanceHint = new QLabel(classCard);
            m_classEnhanceHint->setWordWrap(true);
            m_classEnhanceHint->setStyleSheet(QStringLiteral("color:#ABA697; font-size:12px;"));
            classCard->contentLayout()->addWidget(m_classEnhanceHint);

            m_openColorPageBtn = new QPushButton(QStringLiteral("前往「准星找色」配置辅助找色参数"), classCard);
            m_openColorPageBtn->setObjectName("openColorCrosshairPageBtn");
            m_openColorPageBtn->setCursor(Qt::PointingHandCursor);
            connect(m_openColorPageBtn, &QPushButton::clicked, this, &CrosshairPage::openColorCrosshairRequested);
            classCard->contentLayout()->addWidget(m_openColorPageBtn, 0, Qt::AlignLeft);

            paramLayout->addWidget(classCard);
            paramLayout->addStretch();

            loadConfig();
            connect(&cfg, &ConfigManager::configLoaded, this, &CrosshairPage::loadConfig);
            connect(&cfg, &ConfigManager::crosshairEditorChanged, this, &CrosshairPage::loadConfig);
            return;
        }

        layout = paramLayout;
    }

    auto* regionCard = new CardWidget(
        m_laserMode ? QStringLiteral("镭射取样区域") : QStringLiteral("取样区域"),
        QStringLiteral("color-swatch"));

    QSlider* wSlider = nullptr;
    regionCard->contentLayout()->addWidget(
        FormKit::sliderRow(
            QStringLiteral("宽度（px）"),
            4, m_laserMode ? 4096 : 256,
            m_laserMode ? cfg.laserRectW() : cfg.crosshairRectW(), wSlider, m_rectW));
    connect(m_rectW, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) { if (m_laserMode) ConfigManager::instance().setLaserRectW(v);
                              else ConfigManager::instance().setCrosshairRectW(v); });

    QSlider* hSlider = nullptr;
    regionCard->contentLayout()->addWidget(
        FormKit::sliderRow(
            QStringLiteral("高度（px）"),
            4, m_laserMode ? 4096 : 256,
            m_laserMode ? cfg.laserRectH() : cfg.crosshairRectH(), hSlider, m_rectH));
    connect(m_rectH, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) { if (m_laserMode) ConfigManager::instance().setLaserRectH(v);
                              else ConfigManager::instance().setCrosshairRectH(v); });

    if (!m_laserMode) {
        for(bool x:{true,false}){
            auto* deviation=new QDoubleSpinBox;
            deviation->setObjectName(x?"crosshairMaxDeviationXPercent":"crosshairMaxDeviationYPercent");
            deviation->setRange(0,50);deviation->setDecimals(2);deviation->setSuffix(" %");
            deviation->setValue(x?cfg.crosshairMaxDeviationXPercent():cfg.crosshairMaxDeviationYPercent());
            deviation->setToolTip(QStringLiteral("相对画面中心允许的最大偏离；X按画面宽度、Y按高度计算。50%允许整幅画面，超出上限按未找到处理。每个热键独立保存。"));
            regionCard->contentLayout()->addWidget(FormKit::fieldRow(x?QStringLiteral("X 最大离差（画面宽度）"):QStringLiteral("Y 最大离差（画面高度）"),deviation));
            connect(deviation,QOverload<double>::of(&QDoubleSpinBox::valueChanged),this,[x](double v){auto& c=ConfigManager::instance();if(x)c.setCrosshairMaxDeviationXPercent(v);else c.setCrosshairMaxDeviationYPercent(v);});
        }
        m_algorithm = new QComboBox(this);
        m_algorithm->setObjectName("crosshairAlgorithm");
        m_algorithm->addItems({QStringLiteral("光学形状质心"), QStringLiteral("光学形状整点"),
                               QStringLiteral("自适应显著性质心"), QStringLiteral("邻近轮廓质心"),
                               QStringLiteral("快速稳健质心")});
        m_algorithm->setCurrentIndex(cfg.crosshairAlgorithm());
        m_activationDelay = new QSpinBox(this);
        m_activationDelay->setObjectName("crosshairActivationDelayMs");
        m_activationDelay->setRange(0, 5000);
        m_activationDelay->setSuffix(QStringLiteral(" ms"));
        m_activationDelay->setValue(cfg.crosshairActivationDelayMs());
        m_activationDelay->setToolTip(QStringLiteral("热键按下后立即开始找色；延迟期间仍使用静止中心，时间到后才允许找色结果替代中心。五套算法共用，0 表示立即使用。松键后重新计时；找不到时最多沿用三帧，第四帧回到中心。"));
        regionCard->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("找色替代中心延迟"), m_activationDelay));
        connect(m_activationDelay, QOverload<int>::of(&QSpinBox::valueChanged), this,
            [](int v) { ConfigManager::instance().setCrosshairActivationDelayMs(v); });
        m_algorithm->setToolTip(QStringLiteral("优先识别开镜亮点，也识别彩色十字、圆环、T 形和箭头。黑色预设用于高对比黑刻度及长三臂分划；白色预设用于热成像长白线，腰射白十字只作干扰排除。请启用对应颜色档。光学形状质心：筛选准星形状并保留亚像素坐标；光学形状整点：同样筛选形状，质心坐标向下取整。自适应显著性质心：原有算法，按颜色显著性自适应分割，筛选连通域并计算加权质心。邻近轮廓质心：SuperAI 还原算法，严格 HSV 筛色、2×2 开运算，选择离窗口中心最近的外轮廓质心，保留原版右下各 1px 位移与偶数舍入；搜索窗口居中，最小像素数和闭合半径对此算法不生效。快速稳健质心：低成本颜色分割、连通块与统一置信度筛选，兼容不规则及断开的准星，整片设置范围可返回坐标；疑似背景长条、大色块和难以区分的候选会被排除。强制每帧开启时，新的找色观测与目标检测使用同一帧；关闭时允许使用此前最多 3 个采集帧的已完成结果。未找到时沿用上次有效坐标最多 3 个采集帧，第 4 帧回到屏幕中心，瞄准与自动扳机仍可使用回退坐标；重复使用同一检测帧不增加丢失计数。"));
        regionCard->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("准星找色算法"), m_algorithm));
        connect(m_algorithm, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [](int v) { ConfigManager::instance().setCrosshairAlgorithm(v); });
        m_fullRange = new QCheckBox(QStringLiteral("找色全范围"), this);
        m_fullRange->setObjectName("crosshairFullRange");
        m_fullRange->setChecked(cfg.crosshairFullRange());
        m_fullRange->setToolTip(QStringLiteral("开启：两套光学形状算法按设置区域全范围查找，取消内部额外的中心位置限制；形状与颜色筛选仍保留。关闭：使用原来的中心限制。其他算法和已激活的异形模板原本支持完整取样区域。此选项按热键独立保存，默认关闭。"));
        regionCard->contentLayout()->addWidget(m_fullRange);
        connect(m_fullRange, &QCheckBox::toggled, this,
            [](bool v) { ConfigManager::instance().setCrosshairFullRange(v); });
        QSlider* offsetSlider = nullptr;
        regionCard->contentLayout()->addWidget(
            FormKit::sliderRow(QStringLiteral("垂直偏移（px，正数向下）"),
                               -2048, 2048, cfg.crosshairOffsetY(), offsetSlider, m_offsetY));
        connect(m_offsetY, QOverload<int>::of(&QSpinBox::valueChanged),
                this, [](int v) { ConfigManager::instance().setCrosshairOffsetY(v); });
    }

    if (m_laserMode) {
        auto addInt = [this, regionCard](const QString& label, int value, int min, int max,
                                         QSpinBox*& spin, void (ConfigManager::*setter)(int)) {
            spin = new QSpinBox(this);
            spin->setRange(min, max);
            spin->setValue(value);
            regionCard->contentLayout()->addWidget(FormKit::fieldRow(label, spin));
            connect(spin, QOverload<int>::of(&QSpinBox::valueChanged), this,
                    [setter](int v) { (ConfigManager::instance().*setter)(v); });
        };
        addInt(QStringLiteral("取样中心 X（检测画面 px）"), cfg.laserCenterX(), 0, 8192,
               m_laserCenterX, &ConfigManager::setLaserCenterX);
        addInt(QStringLiteral("取样中心 Y（检测画面 px）"), cfg.laserCenterY(), 0, 8192,
               m_laserCenterY, &ConfigManager::setLaserCenterY);
        addInt(QStringLiteral("瞄点区域中心 X"), cfg.laserTargetCenterX(), 0, 8192,
               m_laserTargetCenterX, &ConfigManager::setLaserTargetCenterX);
        addInt(QStringLiteral("瞄点区域中心 Y"), cfg.laserTargetCenterY(), 0, 8192,
               m_laserTargetCenterY, &ConfigManager::setLaserTargetCenterY);
        addInt(QStringLiteral("瞄点区域宽度"), cfg.laserTargetRectW(), 4, 4096,
               m_laserTargetRectW, &ConfigManager::setLaserTargetRectW);
        addInt(QStringLiteral("瞄点区域高度"), cfg.laserTargetRectH(), 4, 4096,
               m_laserTargetRectH, &ConfigManager::setLaserTargetRectH);
    }

    layout->addWidget(regionCard);
    if(!m_laserMode)layout->addWidget(new ReticleTemplatePanel(this));

    if (!m_laserMode) {
        auto* updateCard = new CardWidget(QStringLiteral("找色更新频率"), QStringLiteral("adjustments"));
        m_forceNewResult = new QCheckBox(QStringLiteral("强制每帧找色"), this);
        m_forceNewResult->setObjectName("crosshairForceNewResult");
        m_forceNewResult->setChecked(cfg.crosshairForceNewResult());
        m_forceNewResult->setToolTip(QStringLiteral("开启：每个推理帧都完成本画面的找色后发布识别结果。关闭：读取独立找色线程已完成的结果，识别不等待找色；只允许本帧或此前最多 3 个采集帧的坐标，不能借用更新画面的准星。"));
        updateCard->contentLayout()->addWidget(m_forceNewResult);
        connect(m_forceNewResult, &QCheckBox::toggled, this,
            [](bool v) { ConfigManager::instance().setCrosshairForceNewResult(v); });
        m_frequencyEnabled = new QCheckBox(QStringLiteral("自定义找色频率倍率"), this);
        m_frequencyEnabled->setObjectName("crosshairFrequencyEnabled");
        m_frequencyEnabled->setChecked(cfg.crosshairFrequencyEnabled());
        updateCard->contentLayout()->addWidget(m_frequencyEnabled);
        m_frequencyMultiplier = new QDoubleSpinBox(this);
        m_frequencyMultiplier->setObjectName("crosshairFrequencyMultiplier");
        m_frequencyMultiplier->setRange(0.1, 16.0);
        m_frequencyMultiplier->setDecimals(2);
        m_frequencyMultiplier->setSingleStep(0.1);
        m_frequencyMultiplier->setSuffix(QStringLiteral(" 倍"));
        m_frequencyMultiplier->setValue(cfg.crosshairFrequencyMultiplier());
        m_frequencyMultiplier->setEnabled(m_frequencyEnabled->isChecked());
        m_frequencyMultiplier->setToolTip(QStringLiteral("目标频率 = 实际推理帧率 × 倍率，受采集帧率与处理性能限制。关闭自定义时按 1 倍调度；强制每帧开启时至少保证每个推理帧找色一次。低频模式仍使用固定 3 个采集帧的保留期限。"));
        updateCard->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("相对推理帧率倍率"), m_frequencyMultiplier));
        connect(m_frequencyEnabled, &QCheckBox::toggled, m_frequencyMultiplier, &QWidget::setEnabled);
        connect(m_frequencyEnabled, &QCheckBox::toggled, this,
            [](bool v) { ConfigManager::instance().setCrosshairFrequencyEnabled(v); });
        connect(m_frequencyMultiplier, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
            [](double v) { ConfigManager::instance().setCrosshairFrequencyMultiplier(v); });
        layout->addWidget(updateCard);
    }

    auto* colorCard = new CardWidget(
        m_laserMode ? QStringLiteral("镭射颜色") : QStringLiteral("准星颜色"),
        QStringLiteral("palette"));

    auto* toolBar = new QHBoxLayout;
    toolBar->setSpacing(8);

    m_presetCombo = new QComboBox(this);
    for (int i = 0; i < kPresetCount - (m_laserMode ? 1 : 0); ++i) {
        m_presetCombo->addItem(QString::fromUtf8(kPresets[i].label));
    }
    m_presetCombo->setMinimumHeight(32);
    toolBar->addWidget(m_presetCombo, 1);

    m_addPresetBtn = new QPushButton(QStringLiteral("应用预设"), this);
    m_addPresetBtn->setCursor(Qt::PointingHandCursor);
    m_addPresetBtn->setMinimumHeight(32);
    m_addPresetBtn->setStyleSheet(QStringLiteral(
        "QPushButton{background:#222226; color:#F0EDE6; border:1px solid rgba(213,181,107,0.08);"
        " border-radius:6px; padding:4px 12px; font-size:12px; font-weight:500;}"
        "QPushButton:hover{background:#2B2923; border-color:rgba(213,181,107,0.15);}"));
    toolBar->addWidget(m_addPresetBtn);

    m_pickColorBtn = new QPushButton(QStringLiteral("屏幕取色"), this);
    m_pickColorBtn->setCursor(Qt::PointingHandCursor);
    m_pickColorBtn->setToolTip(QStringLiteral("在检测预览中移动鼠标，点击画面锁定放大镜，再点击放大镜中的单个像素块取色；右键取消。新颜色的 HSV 范围可在下方调整。"));
    m_pickColorBtn->setMinimumHeight(32);
    m_pickColorBtn->setStyleSheet(QStringLiteral(
        "QPushButton{background:#302A1E; color:#D5B56B; border:1px solid rgba(213,181,107,0.25);"
        " border-radius:6px; padding:4px 14px; font-size:12px; font-weight:600;}"
        "QPushButton:hover{background:#3A3020; border-color:#D5B56B;}"));
    toolBar->addWidget(m_pickColorBtn);

    m_autoFitBtn = new QPushButton(QStringLiteral("一键中心取色"), this);
    m_autoFitBtn->setObjectName("crosshairAutoFitCenter");
    m_autoFitBtn->setCursor(Qt::PointingHandCursor);
    m_autoFitBtn->setToolTip(QStringLiteral("直接从实时采集画面中心 15×15 准星区域自动提取高亮准星色并生成 HSV 区间。"));
    m_autoFitBtn->setMinimumHeight(32);
    m_autoFitBtn->setStyleSheet(QStringLiteral(
        "QPushButton{background:#23281E; color:#9CE07A; border:1px solid rgba(156,224,122,0.28);"
        " border-radius:6px; padding:4px 12px; font-size:12px; font-weight:600;}"
        "QPushButton:hover{background:#2C3425; border-color:#9CE07A;}"));
    toolBar->addWidget(m_autoFitBtn);

    m_addColorBtn = new QPushButton(QStringLiteral("+ 自定义"), this);
    m_addColorBtn->setCursor(Qt::PointingHandCursor);
    m_addColorBtn->setMinimumHeight(32);
    m_addColorBtn->setStyleSheet(QStringLiteral(
        "QPushButton{background:#19191C; color:#DCD7CA; border:1px dashed rgba(213,181,107,0.18);"
        " border-radius:6px; padding:4px 12px; font-size:12px; font-weight:500;}"
        "QPushButton:hover{color:#D5B56B; border-color:#D5B56B; background:#242321;}"));
    toolBar->addWidget(m_addColorBtn);

    colorCard->contentLayout()->addLayout(toolBar);

    m_colorListContainer = new QWidget(this);
    m_colorListLayout = new QVBoxLayout(m_colorListContainer);
    m_colorListLayout->setContentsMargins(0, 6, 0, 0);
    m_colorListLayout->setSpacing(8);
    colorCard->contentLayout()->addWidget(m_colorListContainer);

    layout->addWidget(colorCard);

    // ── 内联实时找色掩码预览卡片 ─────────────────────────────────────────────
    auto* liveCard = new CardWidget(QStringLiteral("实时掩码预览"), QStringLiteral("eye"));
    auto* liveRow = new QHBoxLayout;
    liveRow->setSpacing(12);
    auto makePreviewBox = [this](const QString& placeholder) {
        auto* lbl = new QLabel(placeholder, this);
        lbl->setFixedSize(128, 128);
        lbl->setAlignment(Qt::AlignCenter);
        lbl->setStyleSheet(QStringLiteral(
            "background:#121215; border:1px solid #35322A; border-radius:6px; color:#8E897C; font-size:11px;"));
        return lbl;
    };
    m_liveRoiLabel = makePreviewBox(QStringLiteral("原图 ROI"));
    m_liveMaskLabel = makePreviewBox(QStringLiteral("HSV 掩码"));
    liveRow->addWidget(m_liveRoiLabel);
    liveRow->addWidget(m_liveMaskLabel);
    auto* liveInfo = new QVBoxLayout;
    liveInfo->setSpacing(6);
    m_liveMaskStats = new QLabel(QStringLiteral("等待实时采集画面…（仅在当前页可见时刷新，不占推理开销）"), this);
    m_liveMaskStats->setWordWrap(true);
    m_liveMaskStats->setStyleSheet(QStringLiteral("color:#DCD7CA; font-size:12px;"));
    liveInfo->addWidget(m_liveMaskStats);
    liveInfo->addStretch();
    liveRow->addLayout(liveInfo, 1);
    liveCard->contentLayout()->addLayout(liveRow);
    layout->addWidget(liveCard);

    m_previewTimer = new QTimer(this);
    m_previewTimer->setInterval(150);
    connect(m_previewTimer, &QTimer::timeout, this, &CrosshairPage::pollLiveMaskPreview);

    auto* labCard = new CardWidget(QStringLiteral("取色实验室"), QStringLiteral("color-swatch"));
    auto* labButtons = new QHBoxLayout;
    labButtons->setSpacing(8);
    m_labTargetBtn = new QPushButton(QStringLiteral("采目标色"), this);
    m_labBackgroundBtn = new QPushButton(QStringLiteral("采背景色"), this);
    m_labApplyBtn = new QPushButton(QStringLiteral("加入颜色列表"), this);
    for (auto* button : {m_labTargetBtn, m_labBackgroundBtn, m_labApplyBtn}) {
        button->setMinimumHeight(32);
        button->setCursor(Qt::PointingHandCursor);
        labButtons->addWidget(button);
    }
    m_labApplyBtn->setEnabled(false);
    labCard->contentLayout()->addLayout(labButtons);
    m_labPreviewToggle = new QCheckBox(QStringLiteral("在检测预览中实时显示匹配像素"), this);
    labCard->contentLayout()->addWidget(m_labPreviewToggle);
    m_labSummary = new QLabel(QStringLiteral("先采目标色，再采容易误识别的背景色。"), this);
    m_labSummary->setWordWrap(true);
    m_labSummary->setStyleSheet(QStringLiteral("color:#ABA697; font-size:12px;"));
    labCard->contentLayout()->addWidget(m_labSummary);
    auto* clearLabBtn = new QPushButton(QStringLiteral("清空本次样本"), this);
    clearLabBtn->setCursor(Qt::PointingHandCursor);
    labCard->contentLayout()->addWidget(clearLabBtn);
    layout->addWidget(labCard);

    connect(m_labTargetBtn, &QPushButton::clicked, this,
            [this]() { startColorPick(PickRole::TargetSample); });
    connect(m_labBackgroundBtn, &QPushButton::clicked, this,
            [this]() { startColorPick(PickRole::BackgroundSample); });
    connect(m_labApplyBtn, &QPushButton::clicked, this, &CrosshairPage::applyLabProfile);
    connect(clearLabBtn, &QPushButton::clicked, this, &CrosshairPage::clearLabSamples);
    connect(m_labPreviewToggle, &QCheckBox::toggled, this, &CrosshairPage::updateLabPreview);

    connect(m_addPresetBtn, &QPushButton::clicked, this, [this]() {
        addPreset(m_presetCombo->currentIndex());
    });
    connect(m_addColorBtn, &QPushButton::clicked, this, &CrosshairPage::addNewColor);
    connect(m_pickColorBtn, &QPushButton::clicked, this, &CrosshairPage::toggleColorPick);
    connect(m_autoFitBtn, &QPushButton::clicked, this, &CrosshairPage::autoFitCenterCrosshair);

    m_pickTimer = new QTimer(this);
    m_pickTimer->setInterval(120);
    connect(m_pickTimer, &QTimer::timeout, this, &CrosshairPage::pollPickedColor);

    auto* shapeCard = new CardWidget(
        m_laserMode ? QStringLiteral("镭射找色参数") : QStringLiteral("找色参数"),
        QStringLiteral("target"));

    QSlider* mpSlider = nullptr;
    shapeCard->contentLayout()->addWidget(
        FormKit::sliderRow(
            QStringLiteral("最小像素阈值"),
            1, m_laserMode ? 10000 : 200,
            m_laserMode ? cfg.laserMinPixelCount() : cfg.crosshairMinPixelCount(), mpSlider, m_minPixels));
    connect(m_minPixels, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) { if (m_laserMode) ConfigManager::instance().setLaserMinPixelCount(v);
                              else ConfigManager::instance().setCrosshairMinPixelCount(v); });

    m_minPixels->setObjectName("crosshairMinPixels");
    QSlider* crSlider = nullptr;
    shapeCard->contentLayout()->addWidget(
        FormKit::sliderRow(
            QStringLiteral("闭合滤波半径"),
            0, m_laserMode ? 9 : 7,
            m_laserMode ? cfg.laserCloseRadius() : cfg.crosshairCloseRadius(), crSlider, m_closeRadius));
    connect(m_closeRadius, QOverload<int>::of(&QSpinBox::valueChanged),
            this, [this](int v) { if (m_laserMode) ConfigManager::instance().setLaserCloseRadius(v);
                              else ConfigManager::instance().setCrosshairCloseRadius(v); });
    m_closeRadius->setObjectName("crosshairCloseRadius");
    if (!m_laserMode) {
        m_updateAlgorithmControls = [this, crSlider, mpSlider](int algorithm) {
            const bool templates=ConfigManager::instance().crosshairTemplateEnabled();
            m_closeRadius->setEnabled(templates||algorithm == 2 || algorithm == 4);
            crSlider->setEnabled(m_closeRadius->isEnabled());
            m_minPixels->setEnabled(templates||algorithm != 3);
            mpSlider->setEnabled(m_minPixels->isEnabled());
        };
        connect(m_algorithm, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, m_updateAlgorithmControls);
        connect(findChild<QCheckBox*>("crosshairTemplateEnabled"), &QCheckBox::toggled, this,
                [this] { m_updateAlgorithmControls(ConfigManager::instance().crosshairAlgorithm()); });
        m_minPixels->setToolTip(QStringLiteral("光学形状、自适应显著性及快速稳健质心使用此阈值；邻近轮廓质心按原版轮廓面积筛选，不使用此阈值。"));
        m_closeRadius->setToolTip(QStringLiteral("自适应显著性质心使用此参数执行闭合滤波（半径最大 5）；快速稳健质心使用 0～7 半径连接断线，最小像素和质心只按原始命中像素计算；镭射模式也使用此参数。两套光学形状算法及邻近轮廓质心不使用此参数。"));
    }

    if (m_laserMode) {
        m_laserElongation = new QDoubleSpinBox(this);
        m_laserElongation->setRange(1.0, 30.0);
        m_laserElongation->setSingleStep(0.1);
        m_laserElongation->setValue(cfg.laserMinElongation());
        shapeCard->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("最小线条长宽比"), m_laserElongation));
        connect(m_laserElongation, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
                [](double v) { ConfigManager::instance().setLaserMinElongation(static_cast<float>(v)); });
        m_laserSmooth = new QDoubleSpinBox(this);
        m_laserSmooth->setRange(0.0, 1.0);
        m_laserSmooth->setSingleStep(0.05);
        m_laserSmooth->setDecimals(2);
        m_laserSmooth->setValue(cfg.laserSmooth());
        shapeCard->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("端点平滑强度"), m_laserSmooth));
        connect(m_laserSmooth, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
                [](double v) { ConfigManager::instance().setLaserSmooth(static_cast<float>(v)); });
    }

    layout->addWidget(shapeCard);

    layout->addStretch();

    loadConfig();
    connect(&cfg, &ConfigManager::configLoaded, this, &CrosshairPage::loadConfig);
    if(!m_laserMode)connect(&cfg,&ConfigManager::crosshairEditorChanged,this,&CrosshairPage::loadConfig);
}

CrosshairPage::~CrosshairPage() {
    if (m_pickToken != 0 && crosshair::ArmedToken() == m_pickToken)
        crosshair::CancelColorPick();
    if (m_cpuDemandHeld) {
        cpuFrameDemand.fetch_sub(1, std::memory_order_acq_rel);
        m_cpuDemandHeld = false;
    }
    crosshair::SetColorLabPreview({});
}

void CrosshairPage::showEvent(QShowEvent* event) {
    QWidget::showEvent(event);
    if (m_mode != Mode::ClassCrosshair) {
        if (!m_cpuDemandHeld) {
            cpuFrameDemand.fetch_add(1, std::memory_order_acq_rel);
            m_cpuDemandHeld = true;
        }
        if (m_previewTimer && !m_previewTimer->isActive()) m_previewTimer->start();
    }
    if (!m_binding) return;
    emit refreshHotkeysRequested();
    loadConfig();
}

void CrosshairPage::hideEvent(QHideEvent* event) {
    if (m_previewTimer && m_previewTimer->isActive()) m_previewTimer->stop();
    if (m_cpuDemandHeld) {
        cpuFrameDemand.fetch_sub(1, std::memory_order_acq_rel);
        m_cpuDemandHeld = false;
    }
    QWidget::hideEvent(event);
}

void CrosshairPage::loadConfig() {
    auto& cfg = ConfigManager::instance();
    bool isClassCrosshair = false;
    if (m_binding) {
        const QSignalBlocker bindBlock(m_binding);
        const int previous = cfg.crosshairEditHotkey();
        m_binding->clear();
        for (int i = 0; i < cfg.hotkeyCount(); ++i) {
            const auto hotkey = cfg.hotkey(i);
            if (m_mode == Mode::ClassCrosshair) {
                if (!hotkey.classCrosshairEnabled) continue;
                m_binding->addItem(QStringLiteral("%1 / %2 (%3)")
                    .arg(hotkey.group, hotkey.name, hotkey.keys.join(" + ")), i);
            } else {
                if (!hotkey.crosshairDetectEnabled && !hotkey.classCrosshairEnabled) continue;
                const QString tag = hotkey.classCrosshairEnabled ? QStringLiteral("[类别替代] ") : QStringLiteral("[找色] ");
                m_binding->addItem(tag + QStringLiteral("%1 / %2 (%3)")
                    .arg(hotkey.group, hotkey.name, hotkey.keys.join(" + ")), i);
            }
        }
        int row = m_binding->findData(previous);
        if (row < 0 && m_binding->count() > 0) row = 0;
        m_binding->setCurrentIndex(row);
        const int selected = row < 0 ? -1 : m_binding->itemData(row).toInt();
        if (selected != previous) {
            finishPicking();
            clearLabSamples();
        }
        cfg.setCrosshairEditHotkeySilently(selected);
        m_binding->setEnabled(row >= 0);
        m_parameters->setEnabled(row >= 0);
        m_emptyBinding->setVisible(row < 0);
        if (selected >= 0) {
            isClassCrosshair = cfg.hotkey(selected).classCrosshairEnabled;
        }
    }
    if (m_mode == Mode::ClassCrosshair) {
        if (m_classCard && m_classCombo) {
            const bool enhance = cfg.crosshairClassColorEnhance();
            const int savedClassId = cfg.crosshairClassId();
            {
                const QSignalBlocker block(m_classCombo);
                m_classCombo->clear();
                m_classCombo->addItem(QStringLiteral("未指定"), -1);
                bool foundSaved = (savedClassId < 0);
                for (const auto& opt : cfg.availableClasses()) {
                    const QString label = opt.name.isEmpty()
                        ? QStringLiteral("[%1] class_%1").arg(opt.id)
                        : QStringLiteral("[%1] %2").arg(opt.id).arg(opt.name);
                    m_classCombo->addItem(label, opt.id);
                    if (opt.id == savedClassId) foundSaved = true;
                }
                if (!foundSaved && savedClassId >= 0) {
                    m_classCombo->addItem(QStringLiteral("[%1] class_%1").arg(savedClassId), savedClassId);
                }
                const int idx = m_classCombo->findData(savedClassId);
                m_classCombo->setCurrentIndex(idx >= 0 ? idx : 0);
            }
            {
                const QSignalBlocker bx(m_classOffsetX), by(m_classOffsetY), bc(m_classMinConf),
                    bfw(m_classFovW), bfh(m_classFovH), be(m_classColorEnhance);
                m_classOffsetX->setValue(cfg.crosshairClassOffsetX());
                m_classOffsetY->setValue(cfg.crosshairClassOffsetY());
                m_classMinConf->setValue(cfg.crosshairClassMinConf());
                m_classFovW->setValue(cfg.crosshairClassFovW());
                m_classFovH->setValue(cfg.crosshairClassFovH());
                m_classColorEnhance->setChecked(enhance);
            }
            if (m_openColorPageBtn) m_openColorPageBtn->setVisible(enhance);
            if (m_classEnhanceHint) {
                m_classEnhanceHint->setText(enhance
                    ? QStringLiteral("已开启找色增强：以模型准星框为主锚点，请在左侧「准星找色」页为该热键配置取样区域与颜色，即可提供亚像素微调与漏检兜底。")
                    : QStringLiteral("仅使用模型类别替代画面中心（不占用找色开销）；勾选上方增强后，可在左侧「准星找色」页配置辅助找色参数进行主辅融合。"));
            }
        }
        return;
    }
    if (m_colorModeHint) {
        if (isClassCrosshair) {
            const bool enhance = cfg.crosshairClassColorEnhance();
            m_colorModeHint->setText(enhance
                ? QStringLiteral("当前热键已启用「类别替代 + 准星找色增强」，下方找色区域与颜色配置将作为模型准星的辅助微调与漏检兜底生效。")
                : QStringLiteral("当前热键模式为「类别替代」（尚未勾选找色增强）；如需让下方找色参数作为辅助生效，请在左侧「类别替代」页勾选「启用准星找色增强」。"));
            m_colorModeHint->show();
        } else {
            m_colorModeHint->hide();
        }
    }
    if (m_algorithm) {
        const QSignalBlocker blocker(m_algorithm);
        m_algorithm->setCurrentIndex(ConfigManager::instance().crosshairAlgorithm());
    }
    if (m_updateAlgorithmControls) m_updateAlgorithmControls(cfg.crosshairAlgorithm());
    if (m_forceNewResult) {
        const QSignalBlocker forceBlock(m_forceNewResult), frequencyBlock(m_frequencyEnabled), multiplierBlock(m_frequencyMultiplier);
        m_forceNewResult->setChecked(cfg.crosshairForceNewResult());
        m_frequencyEnabled->setChecked(cfg.crosshairFrequencyEnabled());
        m_frequencyMultiplier->setValue(cfg.crosshairFrequencyMultiplier());
        m_frequencyMultiplier->setEnabled(cfg.crosshairFrequencyEnabled());
    }
    if (m_fullRange) {
        const QSignalBlocker blocker(m_fullRange);
        m_fullRange->setChecked(cfg.crosshairFullRange());
    }
    for(bool x:{true,false})if(auto* w=findChild<QDoubleSpinBox*>(x?"crosshairMaxDeviationXPercent":"crosshairMaxDeviationYPercent")){const QSignalBlocker blocked(w);w->setValue(x?cfg.crosshairMaxDeviationXPercent():cfg.crosshairMaxDeviationYPercent());}
    if (m_activationDelay) {
        const QSignalBlocker blocker(m_activationDelay);
        m_activationDelay->setValue(cfg.crosshairActivationDelayMs());
    }
    const QSignalBlocker blockWidth(m_rectW), blockHeight(m_rectH);
    const QSignalBlocker blockPixels(m_minPixels), blockRadius(m_closeRadius);

    m_rectW->setValue(m_laserMode ? cfg.laserRectW() : cfg.crosshairRectW());
    m_rectH->setValue(m_laserMode ? cfg.laserRectH() : cfg.crosshairRectH());
    if (m_offsetY) {
        const QSignalBlocker blockOffset(m_offsetY);
        m_offsetY->setValue(cfg.crosshairOffsetY());
    }
    m_minPixels->setValue(m_laserMode ? cfg.laserMinPixelCount() : cfg.crosshairMinPixelCount());
    m_closeRadius->setValue(m_laserMode ? cfg.laserCloseRadius() : cfg.crosshairCloseRadius());
    if (m_laserMode) {
        const auto set = [](auto* spin, auto value) { const QSignalBlocker blocker(spin); spin->setValue(value); };
        set(m_laserCenterX, cfg.laserCenterX());
        set(m_laserCenterY, cfg.laserCenterY());
        set(m_laserTargetCenterX, cfg.laserTargetCenterX());
        set(m_laserTargetCenterY, cfg.laserTargetCenterY());
        set(m_laserTargetRectW, cfg.laserTargetRectW());
        set(m_laserTargetRectH, cfg.laserTargetRectH());
        set(m_laserElongation, cfg.laserMinElongation());
        set(m_laserSmooth, cfg.laserSmooth());
    }

    m_colors = m_laserMode ? cfg.laserColors() : cfg.crosshairColors();
    rebuildColorList();
}

void CrosshairPage::rebuildColorList() {
    QLayoutItem* item = nullptr;
    while ((item = m_colorListLayout->takeAt(0)) != nullptr) {
        if (item->widget()) {
            item->widget()->deleteLater();
        }
        delete item;
    }

    if (m_colors.isEmpty()) {
        auto* emptyLabel = new QLabel(m_laserMode
            ? QStringLiteral("暂未配置镭射颜色，可从上方选择预设或点击屏幕取色添加。")
            : QStringLiteral("暂未配置准星颜色，可从上方选择预设或点击屏幕取色添加。"), m_colorListContainer);
        emptyLabel->setStyleSheet(QStringLiteral("color:#8E887A; font-size:12px; padding:12px;"));
        emptyLabel->setAlignment(Qt::AlignCenter);
        m_colorListLayout->addWidget(emptyLabel);
        return;
    }

    const QString spinBoxSS = QStringLiteral(
        "QSpinBox{background:#19191C; border:1px solid #35332D; border-radius:4px;"
        " padding:1px 3px; font-size:12px; font-weight:500; color:#F0EDE6;}"
        "QSpinBox:focus{border-color:#D5B56B;}"
        "QSpinBox::up-button, QSpinBox::down-button{width:0px;}");

    for (int i = 0; i < m_colors.size(); ++i) {
        const int idx = i;
        auto& c = m_colors[idx];

        auto* itemFrame = new QFrame(m_colorListContainer);
        itemFrame->setObjectName(QStringLiteral("colorItemFrame"));
        itemFrame->setStyleSheet(QStringLiteral(
            "QFrame#colorItemFrame{background:#202023; border:1px solid rgba(213,181,107,0.06);"
            " border-radius:8px;}"
            "QFrame#colorItemFrame:hover{border-color:rgba(213,181,107,0.35);}"));

        auto* frameLayout = new QVBoxLayout(itemFrame);
        frameLayout->setContentsMargins(12, 10, 12, 10);
        frameLayout->setSpacing(8);

        auto* headerRow = new QHBoxLayout;
        headerRow->setSpacing(10);

        auto* chk = new QCheckBox(itemFrame);
        chk->setChecked(c.enabled);
        chk->setToolTip(QStringLiteral("启用/禁用该颜色匹配"));
        chk->setCursor(Qt::PointingHandCursor);
        headerRow->addWidget(chk);

        auto* colorDot = new QFrame(itemFrame);
        colorDot->setFixedSize(18, 18);
        auto updateDotColor = [colorDot](int hLo, int hHi, int sLo, int sHi, int vLo, int vHi) {
            QColor qc = computePreviewColor(hLo, hHi, sLo, sHi, vLo, vHi);
            colorDot->setStyleSheet(QStringLiteral(
                "background-color:%1; border:1px solid rgba(213,181,107,0.2); border-radius:9px;")
                .arg(qc.name()));
        };
        updateDotColor(c.hLow, c.hHigh, c.sMin, c.sMax, c.vMin, c.vMax);
        headerRow->addWidget(colorDot);

        auto* nameEdit = new QLineEdit(c.name, itemFrame);
        nameEdit->setPlaceholderText(QStringLiteral("颜色名称"));
        nameEdit->setStyleSheet(QStringLiteral(
            "QLineEdit{background:#19191C; border:1px solid #35332D; border-radius:4px;"
            " padding:2px 8px; font-size:12px; font-weight:500; color:#F0EDE6;}"
            "QLineEdit:focus{border-color:#D5B56B;}"));
        headerRow->addWidget(nameEdit, 1);

        auto* exactChk = new QCheckBox(QStringLiteral("精确 HSV"), itemFrame);
        exactChk->setChecked(c.exactHsv);
        exactChk->setToolTip(QStringLiteral("严格使用这一行的 H/S/V 范围；实验室生成的准星颜色默认启用。"));
        exactChk->setVisible(!m_laserMode);
        headerRow->addWidget(exactChk);

        auto* delBtn = new QPushButton(QStringLiteral("删除"), itemFrame);
        delBtn->setObjectName(QStringLiteral("removeColorButton"));
        delBtn->setFixedSize(46, 26);
        delBtn->setCursor(Qt::PointingHandCursor);
        delBtn->setToolTip(QStringLiteral("移除该颜色"));
        delBtn->setStyleSheet(QStringLiteral(
            "QPushButton#removeColorButton{color:#F28D98; background-color:#321E21;"
            " border:1px solid #693139; border-radius:5px; padding:0;"
            " font-size:12px; font-weight:600;}"
            "QPushButton#removeColorButton:hover{color:#FFFFFF;"
            " background-color:#D23B3B; border-color:#D23B3B;}"));
        headerRow->addWidget(delBtn);

        frameLayout->addLayout(headerRow);

        auto* rangesRow = new QHBoxLayout;
        rangesRow->setSpacing(14);

        auto makeChannelGroup = [&](const QString& tag, const QString& tagColor,
                                    int minVal, int maxVal, int curLo, int curHi,
                                    QSpinBox*& loSpin, QSpinBox*& hiSpin) {
            auto* grp = new QHBoxLayout;
            grp->setSpacing(4);

            auto* tagLbl = new QLabel(tag, itemFrame);
            tagLbl->setStyleSheet(QStringLiteral(
                "color:%1; font-weight:bold; font-size:12px; min-width:14px;").arg(tagColor));
            grp->addWidget(tagLbl);

            loSpin = new QSpinBox(itemFrame);
            loSpin->setRange(minVal, maxVal);
            loSpin->setValue(curLo);
            loSpin->setFixedWidth(52);
            loSpin->setFixedHeight(26);
            loSpin->setAlignment(Qt::AlignCenter);
            loSpin->setStyleSheet(spinBoxSS);
            grp->addWidget(loSpin);

            auto* sep = new QLabel(QStringLiteral("~"), itemFrame);
            sep->setStyleSheet(QStringLiteral("color:#A49E90; font-weight:bold; font-size:12px;"));
            grp->addWidget(sep);

            hiSpin = new QSpinBox(itemFrame);
            hiSpin->setRange(minVal, maxVal);
            hiSpin->setValue(curHi);
            hiSpin->setFixedWidth(52);
            hiSpin->setFixedHeight(26);
            hiSpin->setAlignment(Qt::AlignCenter);
            hiSpin->setStyleSheet(spinBoxSS);
            grp->addWidget(hiSpin);

            rangesRow->addLayout(grp);
        };

        QSpinBox *hLoBox = nullptr, *hHiBox = nullptr;
        QSpinBox *sLoBox = nullptr, *sHiBox = nullptr;
        QSpinBox *vLoBox = nullptr, *vHiBox = nullptr;

        makeChannelGroup(QStringLiteral("H"), QStringLiteral("#D5B56B"), 0, 179, c.hLow, c.hHigh, hLoBox, hHiBox);
        makeChannelGroup(QStringLiteral("S"), QStringLiteral("#2CA02C"), 0, 255, c.sMin, c.sMax, sLoBox, sHiBox);
        makeChannelGroup(QStringLiteral("V"), QStringLiteral("#D97706"), 0, 255, c.vMin, c.vMax, vLoBox, vHiBox);
        rangesRow->addStretch();

        frameLayout->addLayout(rangesRow);

        m_colorListLayout->addWidget(itemFrame);

        auto onValueChanged = [this, idx, chk, exactChk, nameEdit, hLoBox, hHiBox, sLoBox, sHiBox, vLoBox, vHiBox, updateDotColor]() {
            if (idx < 0 || idx >= m_colors.size()) return;
            auto& entry = m_colors[idx];
            entry.enabled = chk->isChecked();
            entry.exactHsv = exactChk->isChecked();
            entry.name = nameEdit->text().trimmed();
            entry.hLow = hLoBox->value();
            entry.hHigh = hHiBox->value();
            entry.sMin = sLoBox->value();
            entry.sMax = sHiBox->value();
            entry.vMin = vLoBox->value();
            entry.vMax = vHiBox->value();
            updateDotColor(entry.hLow, entry.hHigh, entry.sMin, entry.sMax, entry.vMin, entry.vMax);
            saveCrosshairColors();
        };

        connect(chk, &QCheckBox::toggled, this, onValueChanged);
        connect(exactChk, &QCheckBox::toggled, this, onValueChanged);
        connect(nameEdit, &QLineEdit::editingFinished, this, onValueChanged);
        connect(hLoBox, QOverload<int>::of(&QSpinBox::valueChanged), this, onValueChanged);
        connect(hHiBox, QOverload<int>::of(&QSpinBox::valueChanged), this, onValueChanged);
        connect(sLoBox, QOverload<int>::of(&QSpinBox::valueChanged), this, onValueChanged);
        connect(sHiBox, QOverload<int>::of(&QSpinBox::valueChanged), this, onValueChanged);
        connect(vLoBox, QOverload<int>::of(&QSpinBox::valueChanged), this, onValueChanged);
        connect(vHiBox, QOverload<int>::of(&QSpinBox::valueChanged), this, onValueChanged);

        connect(delBtn, &QPushButton::clicked, this, [this, idx]() {
            removeColorAt(idx);
        });
    }
}

void CrosshairPage::saveCrosshairColors() {
    if (m_laserMode) ConfigManager::instance().setLaserColors(m_colors);
    else ConfigManager::instance().setCrosshairColors(m_colors);
}

void CrosshairPage::addPreset(int presetIdx) {
    if (presetIdx < 0 || presetIdx >= kPresetCount) return;
    const auto& p = kPresets[presetIdx];

    ConfigManager::ColorProfile cA;
    cA.name = p.nameA;
    cA.enabled = true;
    cA.hLow = p.hLoA;
    cA.hHigh = p.hHiA;
    cA.sMin = p.sLoA;
    cA.sMax = p.sHiA;
    cA.vMin = p.vLoA;
    cA.vMax = p.vHiA;
    m_colors.append(cA);

    if (p.hasB) {
        ConfigManager::ColorProfile cB;
        cB.name = p.nameB;
        cB.enabled = true;
        cB.hLow = p.hLoB;
        cB.hHigh = p.hHiB;
        cB.sMin = p.sLoB;
        cB.sMax = p.sHiB;
        cB.vMin = p.vLoB;
        cB.vMax = p.vHiB;
        m_colors.append(cB);
    }

    rebuildColorList();
    saveCrosshairColors();
}

void CrosshairPage::addNewColor() {
    ConfigManager::ColorProfile c;
    c.name = QStringLiteral("自定义 %1").arg(m_colors.size() + 1);
    c.enabled = true;
    c.hLow = m_laserMode ? 0 : 40;
    c.hHigh = m_laserMode ? 10 : 85;
    c.sMin = 100;
    c.sMax = 255;
    c.vMin = 100;
    c.vMax = 255;
    m_colors.append(c);

    rebuildColorList();
    saveCrosshairColors();
}

void CrosshairPage::removeColorAt(int index) {
    if (index >= 0 && index < m_colors.size()) {
        m_colors.removeAt(index);
        rebuildColorList();
        saveCrosshairColors();
    }
}

void CrosshairPage::toggleColorPick() {
    startColorPick(PickRole::Direct);
}

void CrosshairPage::startColorPick(PickRole role) {
    if (m_pickToken != 0 && m_pickRole == role) {
        crosshair::CancelColorPick();
        finishPicking();
        return;
    }
    if (m_pickToken != 0) {
        crosshair::CancelColorPick();
        finishPicking();
    }
    auto& cm = ConfigManager::instance();
    if (!cm.showWindow())
        cm.setShowWindow(true);

    m_pickRole = role;
    // 采 3×3 中位数：准星是细线 + 抗锯齿，单像素很容易点到边缘混色像素，
    // 那个样本会把颜色范围整体撑大，最后就是锁背景。
    m_pickToken = crosshair::ArmColorPick(1);
    if (role == PickRole::Direct) m_pickColorBtn->setText(QStringLiteral("取消取色"));
    if (role == PickRole::TargetSample) m_labTargetBtn->setText(QStringLiteral("取消目标采样"));
    if (role == PickRole::BackgroundSample) m_labBackgroundBtn->setText(QStringLiteral("取消背景采样"));
    m_pickTimer->start();
}

void CrosshairPage::pollPickedColor() {
    int h = 0, s = 0, v = 0;
    if (crosshair::TakePickedColor(m_pickToken, h, s, v)) {
        if (m_pickRole == PickRole::Direct) {
            applyPickedColor(h, s, v);
        } else {
            auto& samples = m_pickRole == PickRole::TargetSample
                ? m_labTargets : m_labBackgrounds;
            if (samples.size() >= 32) samples.erase(samples.begin());
            samples.push_back({h, s, v});
            updateLabPreview();
        }
        finishPicking();
    } else if (crosshair::ArmedToken() != m_pickToken) {
        finishPicking();
    }
}

void CrosshairPage::updateLabPreview() {
    const auto result = crosshair::deriveColorLabBands(m_labTargets, m_labBackgrounds);
    m_labApplyBtn->setEnabled(!result.bands.empty());
    if (m_labTargets.empty()) {
        m_labSummary->setText(QStringLiteral("先采目标色，再采容易误识别的背景色；"
            "每次采样取 3×3 中位数，采到准星边缘的混色像素会被自动忽略。"));
    } else {
        QStringList ranges;
        for (const auto& band : result.bands) {
            ranges << QStringLiteral("H %1–%2 · S %3–%4 · V %5–%6")
                .arg(band.h_low).arg(band.h_high)
                .arg(band.s_min).arg(band.s_max)
                .arg(band.v_min).arg(band.v_max);
        }
        QString extra;
        if (result.dropped_samples > 0)
            extra += QStringLiteral("。已忽略 %1 个可疑样本（多半是准星边缘的混色像素）")
                .arg(result.dropped_samples);
        if (result.bands.size() > 1)
            extra += QStringLiteral("。为避开背景色，范围拆成了 %1 段（检测端会取并集，"
                "拆得越多越容易在画质抖动时漏帧）").arg(result.bands.size());
        int enabledColors = 0;
        for (const auto& c : m_colors) if (c.enabled) ++enabledColors;
        if (enabledColors + result.bands.size() > crosshair::kMaxColorBands)
            extra += QStringLiteral("。★ 启用中的颜色档 %1 + 本次 %2 段会超过检测上限 %3 条，"
                "超出的部分不会生效，请先停用不用的颜色档或清空本次样本")
                .arg(enabledColors).arg(result.bands.size()).arg(crosshair::kMaxColorBands);
        m_labSummary->setText(
            QStringLiteral("目标样本 %1，背景样本 %2；背景误命中 %3。候选范围：%4%5%6")
                .arg(m_labTargets.size()).arg(m_labBackgrounds.size())
                .arg(result.background_hits).arg(ranges.join(QStringLiteral(" / ")))
                .arg(extra)
                .arg(result.background_hits > 0
                    ? QStringLiteral("。这些背景色的 S/V 夹在目标样本中间，两个轴都挖不开："
                        "请在准星的不同位置或不同画质下多采几个目标色，或把该背景色再采一次。")
                    : QString()));
    }
    crosshair::SetColorLabPreview(m_labPreviewToggle->isChecked()
        ? result.bands : std::vector<crosshair::ColorLabBand>{});
}

void CrosshairPage::applyLabProfile() {
    const auto result = crosshair::deriveColorLabBands(m_labTargets, m_labBackgrounds);
    if (result.bands.empty()) return;
    const int group = m_colors.size() + 1;
    for (size_t i = 0; i < result.bands.size(); ++i) {
        const auto& band = result.bands[i];
        ConfigManager::ColorProfile profile;
        profile.name = result.bands.size() == 1
            ? QStringLiteral("实验室 %1").arg(group)
            : QStringLiteral("实验室 %1-%2").arg(group).arg(i + 1);
        profile.enabled = true;
        profile.exactHsv = true;
        profile.hLow = band.h_low;
        profile.hHigh = band.h_high;
        profile.sMin = band.s_min;
        profile.sMax = band.s_max;
        profile.vMin = band.v_min;
        profile.vMax = band.v_max;
        m_colors.append(profile);
    }
    rebuildColorList();
    saveCrosshairColors();
}

void CrosshairPage::clearLabSamples() {
    m_labTargets.clear();
    m_labBackgrounds.clear();
    if (!m_labSummary || !m_labApplyBtn || !m_labPreviewToggle) return;
    updateLabPreview();
}

void CrosshairPage::applyPickedColor(int h, int s, int v) {
    const auto bands = crosshair::PickedColorBands(h, s, v);
    const QString base = QStringLiteral("取色 H%1 S%2 V%3").arg(h).arg(s).arg(v);
    for (size_t i = 0; i < bands.size(); ++i) {
        const auto& band = bands[i];
        ConfigManager::ColorProfile profile;
        profile.name = bands.size() == 1 ? base : base + QStringLiteral(" %1").arg(i + 1);
        profile.enabled = true;
        profile.exactHsv = true;
        profile.hLow = band.h_low; profile.hHigh = band.h_high;
        profile.sMin = band.s_min; profile.sMax = band.s_max;
        profile.vMin = band.v_min; profile.vMax = band.v_max;
        // Detection consumes the first 16 enabled bands. A new pick must be
        // active even when the user already has a long palette.
        m_colors.insert(static_cast<int>(i), profile);
    }

    rebuildColorList();
    saveCrosshairColors();
}

void CrosshairPage::finishPicking() {
    m_pickToken = 0;
    if (m_pickTimer)
        m_pickTimer->stop();
    m_pickRole = PickRole::Direct;
    if (!m_pickColorBtn || !m_labTargetBtn || !m_labBackgroundBtn) return;
    m_pickColorBtn->setText(QStringLiteral("屏幕取色"));
    m_labTargetBtn->setText(QStringLiteral("采目标色"));
    m_labBackgroundBtn->setText(QStringLiteral("采背景色"));
    m_pickColorBtn->setStyleSheet(QStringLiteral(
        "QPushButton{background:#302A1E; color:#D5B56B; border:1px solid rgba(213,181,107,0.25);"
        " border-radius:6px; padding:4px 14px; font-size:12px; font-weight:600;}"
        "QPushButton:hover{background:#3A3020; border-color:#D5B56B;}"));
}

void CrosshairPage::autoFitCenterCrosshair() {
    cv::Mat frameCopy;
    {
        std::lock_guard<std::mutex> lk(frameMutex);
        if (!latestFrame.empty()) frameCopy = latestFrame.clone();
    }
    if (frameCopy.empty() || frameCopy.cols < 20 || frameCopy.rows < 20) {
        if (m_liveMaskStats)
            m_liveMaskStats->setText(QStringLiteral("未获取到实时采集画面，请先启动会话/采集再使用「一键中心取色」。"));
        return;
    }
    const int cx = frameCopy.cols / 2;
    const int cy = std::clamp(frameCopy.rows / 2 + (m_offsetY ? m_offsetY->value() : 0), 8, frameCopy.rows - 9);
    const cv::Rect roi(std::max(0, cx - 7), std::max(0, cy - 7),
                       std::min(15, frameCopy.cols - std::max(0, cx - 7)),
                       std::min(15, frameCopy.rows - std::max(0, cy - 7)));
    cv::Mat patch = frameCopy(roi);
    cv::Mat bgr;
    if (patch.channels() == 4) cv::cvtColor(patch, bgr, cv::COLOR_BGRA2BGR);
    else if (patch.channels() == 1) cv::cvtColor(patch, bgr, cv::COLOR_GRAY2BGR);
    else bgr = patch;
    cv::Mat hsv;
    cv::cvtColor(bgr, hsv, cv::COLOR_BGR2HSV);

    // Pick the most salient crosshair pixel (prefer high saturation + high brightness)
    int bestH = 0, bestS = 0, bestV = 0;
    double bestScore = -1.0;
    for (int y = 0; y < hsv.rows; ++y) {
        for (int x = 0; x < hsv.cols; ++x) {
            const cv::Vec3b p = hsv.at<cv::Vec3b>(y, x);
            const double dist = std::hypot(x - hsv.cols * 0.5, y - hsv.rows * 0.5);
            const double centerWeight = 1.0 - std::min(0.4, dist * 0.04);
            const double score = (p[1] * 0.65 + p[2] * 0.35) * centerWeight;
            if (score > bestScore) {
                bestScore = score;
                bestH = p[0]; bestS = p[1]; bestV = p[2];
            }
        }
    }
    if (bestScore >= 0.0) {
        applyPickedColor(bestH, bestS, bestV);
        if (m_liveMaskStats) {
            m_liveMaskStats->setText(
                QStringLiteral("已自动拟合中心准星色：H=%1 S=%2 V=%3，并加入颜色列表顶部。")
                    .arg(bestH).arg(bestS).arg(bestV));
        }
        pollLiveMaskPreview();
    }
}

void CrosshairPage::pollLiveMaskPreview() {
    if (!isVisible() || !m_liveRoiLabel || !m_liveMaskLabel || !m_liveMaskStats) return;
    cv::Mat frameCopy;
    {
        std::lock_guard<std::mutex> lk(frameMutex);
        if (!latestFrame.empty()) frameCopy = latestFrame.clone();
    }
    if (frameCopy.empty() || frameCopy.cols < 16 || frameCopy.rows < 16) return;

    const int rw = std::clamp(m_rectW ? m_rectW->value() : 48, 8, std::min(256, frameCopy.cols));
    const int rh = std::clamp(m_rectH ? m_rectH->value() : 48, 8, std::min(256, frameCopy.rows));
    const int cx = frameCopy.cols / 2;
    const int cy = std::clamp(frameCopy.rows / 2 + (m_offsetY ? m_offsetY->value() : 0), 0, frameCopy.rows - 1);
    const int x0 = std::clamp(cx - rw / 2, 0, frameCopy.cols - rw);
    const int y0 = std::clamp(cy - rh / 2, 0, frameCopy.rows - rh);
    cv::Mat patch = frameCopy(cv::Rect(x0, y0, rw, rh));
    cv::Mat bgr;
    if (patch.channels() == 4) cv::cvtColor(patch, bgr, cv::COLOR_BGRA2BGR);
    else if (patch.channels() == 1) cv::cvtColor(patch, bgr, cv::COLOR_GRAY2BGR);
    else bgr = patch;
    cv::Mat hsv;
    cv::cvtColor(bgr, hsv, cv::COLOR_BGR2HSV);

    cv::Mat mask = cv::Mat::zeros(hsv.size(), CV_8UC1);
    int enabledCount = 0;
    for (const auto& c : m_colors) {
        if (!c.enabled) continue;
        ++enabledCount;
        cv::Mat band;
        if (c.hLow <= c.hHigh) {
            cv::inRange(hsv, cv::Scalar(c.hLow, c.sMin, c.vMin),
                        cv::Scalar(c.hHigh, c.sMax, c.vMax), band);
        } else {
            cv::Mat b1, b2;
            cv::inRange(hsv, cv::Scalar(c.hLow, c.sMin, c.vMin),
                        cv::Scalar(179, c.sMax, c.vMax), b1);
            cv::inRange(hsv, cv::Scalar(0, c.sMin, c.vMin),
                        cv::Scalar(c.hHigh, c.sMax, c.vMax), b2);
            cv::bitwise_or(b1, b2, band);
        }
        cv::bitwise_or(mask, band, mask);
    }

    const int hits = cv::countNonZero(mask);
    const int minPx = m_minPixels ? m_minPixels->value() : 1;
    const double ratio = 100.0 * double(hits) / std::max(1.0, double(rw * rh));

    cv::Mat rgb;
    cv::cvtColor(bgr, rgb, cv::COLOR_BGR2RGB);
    QImage roiImg(rgb.data, rgb.cols, rgb.rows, int(rgb.step), QImage::Format_RGB888);
    m_liveRoiLabel->setPixmap(QPixmap::fromImage(roiImg).scaled(
        m_liveRoiLabel->size(), Qt::KeepAspectRatio, Qt::FastTransformation));

    cv::Mat maskVis;
    cv::cvtColor(mask, maskVis, cv::COLOR_GRAY2RGB);
    QImage maskImg(maskVis.data, maskVis.cols, maskVis.rows, int(maskVis.step), QImage::Format_RGB888);
    m_liveMaskLabel->setPixmap(QPixmap::fromImage(maskImg).scaled(
        m_liveMaskLabel->size(), Qt::KeepAspectRatio, Qt::FastTransformation));

    const bool ok = enabledCount > 0 && hits >= minPx && ratio < 45.0;
    m_liveMaskStats->setText(
        QStringLiteral("ROI %1×%2 · 启用色档 %3 个\n命中像素：%4 px（占比 %5%，阈值 %6）\n状态：%7")
            .arg(rw).arg(rh).arg(enabledCount).arg(hits)
            .arg(ratio, 0, 'f', 1).arg(minPx)
            .arg(enabledCount == 0 ? QStringLiteral("未启用颜色档")
                 : hits < minPx    ? QStringLiteral("未命中（低于最小像素阈值）")
                 : ratio >= 45.0   ? QStringLiteral("背景干扰过大（建议收窄 S/V）")
                                   : QStringLiteral("抓色正常")));
}
