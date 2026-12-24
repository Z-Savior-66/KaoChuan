#include "pages/SessionPage.h"
#include "config/ConfigManager.h"
#include "config/config_bridge.h"
#include "widgets/CardWidget.h"
#include "widgets/FormKit.h"
#include "widgets/ToggleSwitch.h"

#include "config.h"
#include "runtime/inference_geometry.h"
#include "runtime/world_state.h"

#include <mutex>
#include <atomic>

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QScrollArea>
#include <QSlider>
#include <QSpinBox>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>

extern std::atomic<bool> detector_model_changed;
extern Config config;
extern std::recursive_mutex configMutex;

SessionPage::SessionPage(QWidget* parent)
    : QWidget(parent) {
    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);

    auto* container = new QWidget();
    auto* layout = new QVBoxLayout(container);
    layout->setContentsMargins(16, 16, 16, 16);
    layout->setSpacing(14);

    auto& cfg = ConfigManager::instance();

    auto* backendCard = new CardWidget(tr("推理后端"), QStringLiteral("cpu"), container);
    auto* bc = backendCard->contentLayout();

    m_backendStatusLabel = new QLabel(tr("推理后端：TensorRT (CUDA)"));
    m_backendStatusLabel->setToolTip(tr(
        "TRT(CUDA): N 卡专用,延迟最低,需要 CUDA 与 TensorRT 运行时。\n"
        "DirectML 后端已于 2026-09-17 整条移除, 本程序现在只有这一个后端。"));
    bc->addWidget(m_backendStatusLabel);

    {
        std::lock_guard<std::recursive_mutex> lock(configMutex);
        bc->addWidget(FormKit::toggleRow(tr("自适应尺寸"), config.adaptive_inference_size, m_adaptiveSize));
    }
    m_adaptiveSize->setObjectName(QStringLiteral("adaptiveInferenceSize"));
    m_adaptiveSize->setToolTip(tr("宽度不变，高度按 3/4 向上取整到 32 的倍数，上下居中裁切。\n"
        "采集、准星找色、推理坐标和预览同步切换；运行时切换会重新加载引擎。\n"
        "动态模型使用矩形输入；固定模型等比例补边，不会直接改变固定网络尺寸。"));
    m_adaptiveSizeLabel = new QLabel;
    m_adaptiveSizeLabel->setObjectName(QStringLiteral("adaptiveInferenceSizeHint"));
    m_adaptiveSizeLabel->setWordWrap(true);
    m_adaptiveSizeLabel->setProperty("class", "secondary");
    bc->addWidget(m_adaptiveSizeLabel);
    connect(m_adaptiveSize, &ToggleSwitch::toggled, this, [this](bool enabled) {
        {
            std::lock_guard<std::recursive_mutex> lock(configMutex);
            runtime::setAdaptiveInferenceSize(config, enabled);
        }
        ConfigBridge::instance().markDirty();
        detector_model_changed.store(true);
        refreshAdaptiveSize();
    });
    auto* sizeTimer = new QTimer(this);
    connect(sizeTimer, &QTimer::timeout, this, &SessionPage::refreshAdaptiveSize);
    sizeTimer->start(500);
    refreshAdaptiveSize();

    layout->addWidget(backendCard);

    auto* previewCard = new CardWidget(tr("检测预览"), QStringLiteral("eye"), container);
    auto* pc = previewCard->contentLayout();

    auto* previewToggleRow = FormKit::toggleRow(tr("启用独立检测预览窗口"), cfg.showWindow(), m_showWindow);
    pc->addWidget(previewToggleRow);
    m_showWindow->setToolTip(tr(
        "开启后弹出一个独立窗口,实时叠画检测框/锁定目标/瞄准 FOV,\n"
        "用来验证模型识别和瞄准逻辑;不影响游戏画面与瞄准。"));

    pc->addWidget(FormKit::toggleRow(tr("显示左下角状态文字"),
        cfg.showPreviewStatusText(), m_showPreviewStatusText));
    m_showPreviewStatusText->setToolTip(tr(
        "控制预览左下角的跟踪、跟随、扳机和准星状态文字。"
        "动态 FOV、检测框和准星找色标记保持显示。"));
    connect(m_showPreviewStatusText, &ToggleSwitch::toggled, this, [](bool value) {
        ConfigManager::instance().setShowPreviewStatusText(value);
    });

    pc->addWidget(FormKit::toggleRow(tr("显示控制器像素死区（外圈 / 20% 内圈）"),false,m_showDeadzone));m_showDeadzone->setObjectName("showDeadzone");
    pc->addWidget(FormKit::toggleRow(tr("显示百分比死区范围（按目标框裁切）"),false,m_showPercentDeadzone));m_showPercentDeadzone->setObjectName("showPercentDeadzone");
    connect(m_showDeadzone,&ToggleSwitch::toggled,this,[](bool value){{std::lock_guard lock(configMutex);config.show_deadzone=value;}ConfigBridge::instance().markDirty();});
    connect(m_showPercentDeadzone,&ToggleSwitch::toggled,this,[](bool value){{std::lock_guard lock(configMutex);config.show_percent_deadzone=value;}ConfigBridge::instance().markDirty();});
    layout->addWidget(previewCard);

    auto* cudaCard = new CardWidget(tr("CUDA 设置"), QStringLiteral("settings"), container);
    cudaCard->setCollapsible(true);
    cudaCard->setCollapsed(true);
    auto* gc = cudaCard->contentLayout();

    {
        std::lock_guard<std::recursive_mutex> lk(configMutex);
        gc->addWidget(FormKit::toggleRow(tr("CUDA Graph"), config.use_cuda_graph, m_cudaGraph));
        gc->addWidget(FormKit::toggleRow(tr("GPU 独占模式"), config.enableGpuExclusiveMode, m_gpuExclusive));

        QSlider* gpuSlider = nullptr;
        gc->addWidget(FormKit::sliderRow(tr("GPU 显存"), 256, 8192, config.gpuMemoryReserveMB,
                                         gpuSlider, m_gpuReserve, QStringLiteral(" MB")));
        m_gpuReserve->setSingleStep(256);

        QSlider* cpuSlider = nullptr;
        gc->addWidget(FormKit::sliderRow(tr("CPU 核心"), 0, 32, config.cpuCoreReserveCount,
                                         cpuSlider, m_cpuReserve));
        m_cpuReserve->setToolTip(tr("0 = 使用系统默认调度，不限制应用可用核心。"));

        QSlider* memorySlider = nullptr;
        gc->addWidget(FormKit::sliderRow(tr("系统内存"), 0, 32768, config.systemMemoryReserveMB,
                                         memorySlider, m_systemMemoryReserve, QStringLiteral(" MB")));
        m_systemMemoryReserve->setSingleStep(256);
    }

    cudaCard->setToolTip(tr("GPU/CPU/系统资源预留与 GPU 独占模式在下次启动应用时生效。"));

    connect(m_cudaGraph, &ToggleSwitch::toggled, this, [this](bool v) {
        std::lock_guard<std::recursive_mutex> lk(configMutex);
        config.use_cuda_graph = v;
        ConfigBridge::instance().markDirty();
    });
    connect(m_gpuExclusive, &ToggleSwitch::toggled, this, [this](bool v) {
        std::lock_guard<std::recursive_mutex> lk(configMutex);
        config.enableGpuExclusiveMode = v;
        ConfigBridge::instance().markDirty();
    });
    connect(m_gpuReserve, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) {
        std::lock_guard<std::recursive_mutex> lk(configMutex);
        config.gpuMemoryReserveMB = v;
        ConfigBridge::instance().markDirty();
    });
    connect(m_cpuReserve, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) {
        std::lock_guard<std::recursive_mutex> lk(configMutex);
        config.cpuCoreReserveCount = v;
        ConfigBridge::instance().markDirty();
    });
    connect(m_systemMemoryReserve, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) {
        std::lock_guard<std::recursive_mutex> lk(configMutex);
        config.systemMemoryReserveMB = v;
        ConfigBridge::instance().markDirty();
    });

    layout->addWidget(cudaCard);

    layout->addStretch();

    scroll->setWidget(container);
    root->addWidget(scroll);

    connect(m_showWindow, &ToggleSwitch::toggled,
            this, &SessionPage::onShowWindowChanged);
    connect(&cfg, &ConfigManager::configChanged, this, [this] {
        const bool show = ConfigManager::instance().showWindow();
        if (m_showWindow && m_showWindow->isChecked() != show) {
            const QSignalBlocker blocker(m_showWindow);
            m_showWindow->setChecked(show);
        }
    });
    connect(&cfg, &ConfigManager::configLoaded,
            this, &SessionPage::loadConfig);
}

void SessionPage::onShowWindowChanged(bool checked) {
    ConfigManager::instance().setShowWindow(checked);
}

void SessionPage::loadConfig() {
    auto& cfg = ConfigManager::instance();

    m_backendStatusLabel->setText(tr("推理后端：TensorRT (CUDA)"));
    refreshAdaptiveSize();

    m_showWindow->blockSignals(true);
    m_showWindow->setChecked(cfg.showWindow());
    m_showWindow->blockSignals(false);

    m_showPreviewStatusText->blockSignals(true);
    m_showPreviewStatusText->setChecked(cfg.showPreviewStatusText());
    m_showPreviewStatusText->blockSignals(false);

    {
        std::lock_guard<std::recursive_mutex> lk(configMutex);
        {const QSignalBlocker a(m_showDeadzone),b(m_showPercentDeadzone);m_showDeadzone->setChecked(config.show_deadzone);m_showPercentDeadzone->setChecked(config.show_percent_deadzone);}
        m_cudaGraph->blockSignals(true);
        m_cudaGraph->setChecked(config.use_cuda_graph);
        m_cudaGraph->blockSignals(false);
        m_gpuExclusive->blockSignals(true);
        m_gpuExclusive->setChecked(config.enableGpuExclusiveMode);
        m_gpuExclusive->blockSignals(false);
        m_gpuReserve->blockSignals(true);
        m_gpuReserve->setValue(config.gpuMemoryReserveMB);
        m_gpuReserve->blockSignals(false);
        m_cpuReserve->blockSignals(true);
        m_cpuReserve->setValue(config.cpuCoreReserveCount);
        m_cpuReserve->blockSignals(false);
        m_systemMemoryReserve->blockSignals(true);
        m_systemMemoryReserve->setValue(config.systemMemoryReserveMB);
        m_systemMemoryReserve->blockSignals(false);
    }

}

void SessionPage::refreshAdaptiveSize() {
    std::lock_guard<std::recursive_mutex> lock(configMutex);
    const QSignalBlocker blocker(m_adaptiveSize);
    m_adaptiveSize->setChecked(config.adaptive_inference_size);
    const auto size = runtime::detectionSize(config.detection_resolution,config.adaptive_inference_size);
    const auto input = runtime::alignedModelSize(size);
    QString text = tr("当前裁切：%1 × %2").arg(size.width).arg(size.height);
    if (config.adaptive_inference_size) {
        text += tr("\n动态模型输入：%1 × %2（32 像素对齐）；固定模型或受限引擎等比例补边。")
            .arg(input.width).arg(input.height);
    }
    m_adaptiveSizeLabel->setText(text);
}
