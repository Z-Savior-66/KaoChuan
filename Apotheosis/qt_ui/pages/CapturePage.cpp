#include "pages/CapturePage.h"
#include "config/ConfigManager.h"
#include "widgets/CardWidget.h"
#include "widgets/FormKit.h"
#include "widgets/IconFont.h"
#include "widgets/ToggleSwitch.h"

#include "capture/capture_card_probe.h"
#include "capture/magewell_capture.h"
#include "capture/hws_capture.h"
#include "capture/stream_capture.h"
#include "capture/ndi_capture.h"
#include "capture/l2_capture.h"
#include "capture/dxgi_capture.h"
#include "capture/win32_capture.h"
#include "capture/wgc_capture.h"
#include <QTimer>

#include <algorithm>
#include <iostream>
#include <utility>
#include <QComboBox>
#include <QCheckBox>
#include <QFont>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPixmap>
#include <QPoint>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>
#include <QThread>
#include <memory>

namespace {

QIcon iconFromGlyph(const QString& name, int px, const QString& color) {
    if (!IconFont::available())
        return QIcon();
    const qreal dpr = 2.0;
    QPixmap pm(QSize(static_cast<int>(px * dpr), static_cast<int>(px * dpr)));
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setFont(IconFont::font(px));
    p.setPen(QColor(color));
    p.drawText(QRectF(0, 0, px, px), Qt::AlignCenter,
               QString(IconFont::glyph(name)));
    p.end();
    return QIcon(pm);
}

}

CapturePage::CapturePage(QWidget* parent)
    : QWidget(parent) {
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

    buildCardCard(layout);

    layout->addStretch();

    auto& cfg = ConfigManager::instance();
    connect(&cfg, &ConfigManager::configLoaded, this, &CapturePage::onLoadConfig);
    onLoadConfig();
}

void CapturePage::buildCardCard(QVBoxLayout* layout) {
    m_cardCard = new CardWidget(
        QStringLiteral("采集卡"),
        QStringLiteral("device-camera-phone"));

    m_error = new QLabel;
    m_error->setWordWrap(true);
    m_error->setStyleSheet(QStringLiteral("color:#ff6b6b;"));
    m_cardCard->contentLayout()->addWidget(m_error);
    m_error->hide();

    m_sourceCombo = new QComboBox;
    m_sourceCombo->addItem(QStringLiteral("采集卡"), QStringLiteral("device"));
    m_sourceCombo->addItem(QStringLiteral("OBS / FFmpeg · UDP"), QStringLiteral("udp"));
    m_sourceCombo->addItem(QStringLiteral("OBS / FFmpeg · TCP"), QStringLiteral("tcp"));
    m_sourceCombo->addItem(QStringLiteral("NDI · 低延迟接收"), QStringLiteral("ndi"));
    m_sourceCombo->addItem(QStringLiteral("Thorn L2 · 网卡二层直连"), QStringLiteral("l2"));
    m_sourceCombo->addItem(QStringLiteral("DXGI · 屏幕截图（无需采集卡）"), QStringLiteral("dxgi"));
    m_sourceCombo->addItem(QStringLiteral("Win32 · GDI 屏幕采集"),QStringLiteral("win32"));
    m_sourceCombo->addItem(QStringLiteral("WGC · 指定窗口 / 屏幕"),QStringLiteral("wgc"));
    m_sourceCombo->setObjectName("captureSource");
    m_cardCard->contentLayout()->addWidget(
        FormKit::fieldRow(QStringLiteral("采集来源"), m_sourceCombo));
    connect(m_sourceCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &CapturePage::onSourceChanged);

    m_deviceApiCombo = new QComboBox;
    m_deviceApiCombo->addItem(QStringLiteral("Media Foundation (MF)"), QStringLiteral("mf"));
    m_deviceApiCombo->addItem(QStringLiteral("DirectShow (DS)"), QStringLiteral("dshow"));
    m_deviceApiCombo->addItem(QStringLiteral("创世 HWS SDK"), QStringLiteral("hws"));
    m_deviceApiCombo->setToolTip(QStringLiteral(
        "选择打开采集卡时使用的 Windows 接口。MF 与 DS 分别枚举和打开设备，不会在打开失败时自动切换接口。"));
    m_deviceApiRow = FormKit::fieldRow(QStringLiteral("采集卡接口"), m_deviceApiCombo);
    m_cardCard->contentLayout()->addWidget(m_deviceApiRow);
    connect(m_deviceApiCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &CapturePage::onDeviceApiChanged);

    m_streamUrl = new QLineEdit;
    m_streamUrl->setPlaceholderText(QStringLiteral("udp://0.0.0.0:23000"));
    m_streamUrl->setToolTip(QStringLiteral(
        "UDP 接收示例：udp://0.0.0.0:23000?fifo_size=500000&overrun_nonfatal=1\n"
        "TCP 监听示例：tcp://0.0.0.0:23000（自动监听）\n"
        "先启动 Apotheosis，再在 OBS/FFmpeg 中开始向同一端口发送 MPEG-TS 视频流。"));
    m_streamRow = FormKit::fieldRow(QStringLiteral("接收地址"), m_streamUrl);
    m_cardCard->contentLayout()->addWidget(m_streamRow);
    connect(m_streamUrl, &QLineEdit::editingFinished,
            this, &CapturePage::onStreamUrlEdited);

    const QString streamNote = QStringLiteral(
        "OBS：输出模式选“高级” → 自定义输出 (FFmpeg) → 输出到 URL；"
        "容器选 MPEG-TS。UDP 发送到 udp://本机IP:23000；"
        "TCP 发送到 tcp://本机IP:23000（OBS 端不要加 listen=1）。");
    m_streamUrl->setToolTip(m_streamUrl->toolTip() + "\n\n" + streamNote);

    m_ndiSource = new QComboBox;
    m_ndiSource->setEditable(true);
    m_ndiSource->setInsertPolicy(QComboBox::NoInsert);
    m_ndiSource->lineEdit()->setPlaceholderText(QStringLiteral("发现后选择，或输入完整源名：电脑名 (Apotheosis)"));
    m_ndiSource->setToolTip(QStringLiteral("精确匹配完整 NDI 源名；断线后自动等待同名源恢复。\n加密模式自动查询 NDI 环境配置中已应用的发送端 IP，无需广播发现。"));
    m_ndiRefresh = new QPushButton(QStringLiteral("发现源"));
    FormKit::matchInputHeight(m_ndiRefresh, m_ndiSource);
    auto* ndiContent = new QWidget;
    auto* ndiLayout = new QHBoxLayout(ndiContent);
    ndiLayout->setContentsMargins(0, 0, 0, 0);
    ndiLayout->setSpacing(8);
    ndiLayout->addWidget(m_ndiSource, 1);
    ndiLayout->addWidget(m_ndiRefresh);
    m_ndiRow = FormKit::fieldRow(QStringLiteral("NDI 源"), ndiContent);
    m_cardCard->contentLayout()->addWidget(m_ndiRow);
    connect(m_ndiRefresh, &QPushButton::clicked, this, &CapturePage::refreshNdiSources);
    connect(m_ndiSource->lineEdit(), &QLineEdit::editingFinished, this, &CapturePage::onNdiSourceEdited);
    connect(m_ndiSource, QOverload<int>::of(&QComboBox::activated), this, [this](int) { onNdiSourceEdited(); });

    m_l2Device = new QComboBox;
    m_l2Device->setObjectName("captureL2Device");
    m_l2Device->setToolTip(QStringLiteral(
        "选择接收 Thorn 发送端 EtherType 0x88B5 视频帧的本机网卡（需安装 Npcap）。"));
    m_l2Refresh = new QPushButton(QStringLiteral("刷新网卡"));
    FormKit::matchInputHeight(m_l2Refresh, m_l2Device);
    auto* l2Content = new QWidget;
    auto* l2Layout = new QHBoxLayout(l2Content);
    l2Layout->setContentsMargins(0, 0, 0, 0);
    l2Layout->setSpacing(8);
    l2Layout->addWidget(m_l2Device, 1);
    l2Layout->addWidget(m_l2Refresh);
    m_l2Row = FormKit::fieldRow(QStringLiteral("L2 网卡"), l2Content);
    m_cardCard->contentLayout()->addWidget(m_l2Row);
    m_l2Note = new QLabel(QStringLiteral(
        "直接用 Npcap 监听网卡原始帧（EtherType 0x88B5），无需经 ThornForwarder UDP 中转；\n"
        "发送端「副机 MAC」需填上面所选网卡的 MAC，并安装 Npcap（勾选 WinPcap API 兼容模式）。"));
    m_l2Note->setWordWrap(true);
    m_l2Note->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_l2Note->setStyleSheet(QStringLiteral("color:#ABA697;font-size:12px;"));
    m_cardCard->contentLayout()->addWidget(m_l2Note);
    connect(m_l2Refresh, &QPushButton::clicked, this, &CapturePage::refreshL2Devices);
    connect(m_l2Device, QOverload<int>::of(&QComboBox::activated), this, &CapturePage::onL2DeviceChanged);

    m_dxgiOutput = new QComboBox;
    m_dxgiOutput->setToolTip(QStringLiteral(
        "选择要截取的显示器；“主显示器”会自动跟随系统的主显示器。\n"
        "送去检测的是该显示器正中心的正方形，边长等于检测分辨率。"));
    m_dxgiRefresh = new QPushButton(QStringLiteral("刷新"));
    FormKit::matchInputHeight(m_dxgiRefresh, m_dxgiOutput);
    auto* dxgiContent = new QWidget;
    auto* dxgiLayout = new QHBoxLayout(dxgiContent);
    dxgiLayout->setContentsMargins(0, 0, 0, 0);
    dxgiLayout->setSpacing(8);
    dxgiLayout->addWidget(m_dxgiOutput, 1);
    dxgiLayout->addWidget(m_dxgiRefresh);
    m_dxgiRow = FormKit::fieldRow(QStringLiteral("显示器"), dxgiContent);
    m_cardCard->contentLayout()->addWidget(m_dxgiRow);
    m_dxgiNote = new QLabel(QStringLiteral(
        "直接读取显卡正在输出的画面，不需要采集卡，也不含鼠标指针。独占全屏的游戏可能截不到，"
        "请使用无边框窗口化；HDR 显示器和旋转的显示器暂不支持；锁屏或切换分辨率时会自动恢复。"));
    m_dxgiNote->setWordWrap(true);
    m_dxgiNote->setStyleSheet(QStringLiteral("color:#ABA697;font-size:12px;"));
    m_cardCard->contentLayout()->addWidget(m_dxgiNote);
    connect(m_dxgiRefresh, &QPushButton::clicked, this, &CapturePage::refreshDxgiOutputs);
    connect(m_dxgiOutput, QOverload<int>::of(&QComboBox::activated), this, &CapturePage::onDxgiOutputChanged);
    m_wgcTarget=new QComboBox;m_wgcTarget->setObjectName("captureWgcTarget");
    auto* wgcRefresh=new QPushButton(QStringLiteral("刷新窗口 / 屏幕"));FormKit::matchInputHeight(wgcRefresh,m_wgcTarget);auto* wgcContent=new QWidget;
    auto* wgcLayout=new QHBoxLayout(wgcContent);wgcLayout->setContentsMargins(0,0,0,0);wgcLayout->setSpacing(8);wgcLayout->addWidget(m_wgcTarget,1);wgcLayout->addWidget(wgcRefresh);
    m_wgcRow=FormKit::fieldRow(QStringLiteral("WGC 采集对象"),wgcContent);m_cardCard->contentLayout()->addWidget(m_wgcRow);
    m_wgcNote=new QLabel;m_wgcNote->setObjectName("captureWgcStatus");m_wgcNote->setWordWrap(true);m_cardCard->contentLayout()->addWidget(m_wgcNote);
    connect(wgcRefresh,&QPushButton::clicked,this,&CapturePage::refreshWgcTargets);
    connect(m_wgcTarget,&QComboBox::activated,this,[this](int index){if(m_restoring||index<0)return;ConfigManager::instance().setCaptureWgcTarget(m_wgcTarget->itemData(index).toString());clearError();});
    auto* wgcTimer=new QTimer(this);wgcTimer->setInterval(500);connect(wgcTimer,&QTimer::timeout,this,[this]{
        if(m_sourceCombo->currentData().toString()=="wgc")m_wgcNote->setText(QString::fromStdString(wgc_capture::ReadStatus().message)+QStringLiteral("\nWindows 10 1903+；采集对象中心正方形，不含鼠标。最小化窗口可能不更新；系统捕获边框保持显示。"));
    });wgcTimer->start();

    m_devCombo = new QComboBox;
    m_devCombo->setToolTip(tr(
        "系统实际枚举到的视频采集卡。\n"
        "只有一张卡也请显式选择 —— 你选的那张不在时程序不会自动换一张。"));

    m_refreshBtn = new QPushButton;
    m_refreshBtn->setCursor(Qt::PointingHandCursor);
    m_refreshBtn->setToolTip(tr(
        "重新枚举采集卡, 并读取每张卡真实支持的 格式 / 分辨率 / 帧率。\n"
        "每张卡需要 20-300ms, 所以只在打开本页或手动点击时执行。"));
    FormKit::matchInputHeight(m_refreshBtn, m_devCombo, true);
    if (IconFont::available()) {
        m_refreshBtn->setIcon(iconFromGlyph(QStringLiteral("refresh"), 15,
                                           QStringLiteral("#BCB7AA")));
        m_refreshBtn->setIconSize(QSize(15, 15));
    } else {
        m_refreshBtn->setText(QStringLiteral("\u21bb"));
    }
    connect(m_refreshBtn, &QPushButton::clicked, this, &CapturePage::refreshDevices);

    auto* devRow = new QWidget;
    auto* devRowLayout = new QHBoxLayout(devRow);
    devRowLayout->setContentsMargins(0, 0, 0, 0);
    devRowLayout->setSpacing(8);
    devRowLayout->addWidget(m_devCombo, 1);
    devRowLayout->addWidget(m_refreshBtn, 0, Qt::AlignVCenter);

    m_cardCard->contentLayout()->addWidget(
        FormKit::fieldRow(QStringLiteral("采集卡"), devRow));
    connect(m_devCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &CapturePage::onDeviceChanged);

    m_fmtCombo = new QComboBox;
    m_fmtCombo->setToolTip(tr(
        "当前采集卡真实支持的像素格式, 按延迟从低到高排列。\n"
        "NV12 / YUY2 / RGB32 是未压缩格式, 没有编解码往返, 延迟最低;\n"
        "MJPG 需要卡内编码 + 进程内解码, 但在高分辨率高帧率下更省带宽。"));
    m_cardCard->contentLayout()->addWidget(
        FormKit::fieldRow(QStringLiteral("像素格式"), m_fmtCombo));
    connect(m_fmtCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &CapturePage::onFormatChanged);

    m_resCombo = new QComboBox;
    m_resCombo->setToolTip(tr(
        "当前格式下设备真实支持的分辨率。换成别的格式, 这里的可选项会跟着变。"));
    m_cardCard->contentLayout()->addWidget(
        FormKit::fieldRow(QStringLiteral("分辨率"), m_resCombo));
    connect(m_resCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &CapturePage::onResolutionChanged);

    m_fpsCombo = new QComboBox;
    m_fpsCombo->setToolTip(tr(
        "当前 格式 + 分辨率 下设备真实支持的帧率。\n"
        "换个格式或分辨率, 这里的可选项会跟着变 —— 不支持的帧率不会出现。"));
    m_cardCard->contentLayout()->addWidget(
        FormKit::fieldRow(QStringLiteral("帧率"), m_fpsCombo));
    connect(m_fpsCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, &CapturePage::onFpsChanged);

    m_manualToggle = new QCheckBox(QStringLiteral("手动指定"));
    m_manualToggle->setToolTip(tr(
        "设备能力列表里没有你要的组合时，打开这里直接填 宽 × 高 @ 帧率。\n"
        "采集启动时会按你填的值直接向设备申请：设备接受就用（说明它其实支持，只是没在列表里声明）；\n"
        "设备不接受会在日志里原样报出它的错误码，例如 MF_E_INVALIDMEDIATYPE 表示驱动/固件不接受该媒体类型。\n"
        "注意：这里不会让主机去缩放，只用设备真实协商出来的分辨率。"));
    m_manualW   = new QSpinBox;
    m_manualH   = new QSpinBox;
    m_manualFps = new QSpinBox;
    for (QSpinBox* spin : { m_manualW, m_manualH }) {
        spin->setRange(16, 8192);
        spin->setSingleStep(2);
        spin->setValue(640);
    }
    m_manualH->setValue(480);
    m_manualFps->setRange(1, 1000);
    m_manualFps->setValue(240);
    auto* manualRow = new QWidget;
    auto* manualLayout = new QHBoxLayout(manualRow);
    manualLayout->setContentsMargins(0, 0, 0, 0);
    manualLayout->setSpacing(6);
    manualLayout->addWidget(m_manualToggle, 1);
    manualLayout->addWidget(m_manualW);
    manualLayout->addWidget(new QLabel(QStringLiteral("×")));
    manualLayout->addWidget(m_manualH);
    manualLayout->addWidget(new QLabel(QStringLiteral("@")));
    manualLayout->addWidget(m_manualFps);
    manualLayout->addWidget(new QLabel(QStringLiteral("fps")));
    m_cardCard->contentLayout()->addWidget(
        FormKit::fieldRow(QStringLiteral("自定义分辨率"), manualRow));
    connect(m_manualToggle, &QCheckBox::toggled, this, [this](bool on) {
        if (m_restoring) return;
        ConfigManager::instance().setCaptureManual(on);
        updateSourceUi();
        applySelectionToConfig();
    });
    for (QSpinBox* spin : { m_manualW, m_manualH, m_manualFps })
        connect(spin, QOverload<int>::of(&QSpinBox::valueChanged),
                this, [this](int) { applySelectionToConfig(); });

    m_gpuDecode = new ToggleSwitch;
    m_gpuDecode->setToolTip(tr(
        "MJPG 用 nvJPEG 在 GPU 上解码, 原始格式用 NPP / CUDA kernel 转换,\n"
        "产出 GPU 帧直送 TensorRT, 延迟最低。"));
    m_cardCard->contentLayout()->addWidget(
        FormKit::fieldRow(QStringLiteral("GPU 解码"), m_gpuDecode));
    connect(m_gpuDecode, &ToggleSwitch::toggled,
            this, [](bool on) { ConfigManager::instance().setCaptureGpuDecode(on); });

    m_nv12Direct=new ToggleSwitch;
    m_nv12Direct->setObjectName("captureNv12Direct");
    m_nv12Direct->setToolTip(QStringLiteral(
        "只保留最新原始 NV12，检测器取走后才上传和转换。支持原生 MF / DS 的无需缩放模式。\n"
        "预览、截图、自动保存、圆形遮罩、镭射、异步找色等需要完整图像的场景沿用原路径。关闭可对照原流程。"));
    m_cardCard->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("NV12 按需处理"),m_nv12Direct));
    connect(m_nv12Direct,&ToggleSwitch::toggled,this,[](bool on){ConfigManager::instance().setCaptureNv12Direct(on);});
    m_crosshairOverlap=new ToggleSwitch;
    m_crosshairOverlap->setObjectName("crosshairInferenceOverlap");
    m_crosshairOverlap->setToolTip(QStringLiteral(
        "检测器选定图像后尽早启动该帧找色，与推理重叠。强制新结果开启时仍等待同一帧完成；\n"
        "关闭此项恢复推理后再找色。不会改变找色算法、三帧保留和中心回退规则。\n"
        "启用额外找色频率时沿用原流程，避免同一帧重复计算。"));
    m_cardCard->contentLayout()->addWidget(FormKit::fieldRow(QStringLiteral("同帧找色并行"),m_crosshairOverlap));
    connect(m_crosshairOverlap,&ToggleSwitch::toggled,this,[](bool on){ConfigManager::instance().setCrosshairInferenceOverlap(on);});

    m_capSummary = new QLabel;
    m_capSummary->setWordWrap(true);
    m_capSummary->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_cardCard->contentLayout()->addWidget(
        FormKit::fieldRow(QStringLiteral("设备能力"), m_capSummary));

    m_recommend = new QLabel;
    m_recommend->setWordWrap(true);
    m_recommend->setTextInteractionFlags(Qt::TextSelectableByMouse);
    m_cardCard->contentLayout()->addWidget(
        FormKit::fieldRow(QStringLiteral("推荐配置"), m_recommend));

    layout->addWidget(m_cardCard);
}

const MFDeviceInfo* CapturePage::currentDevice() const {
    const int i = m_devCombo->currentIndex();
    if (i < 0 || i >= static_cast<int>(m_devices.size()))
        return nullptr;
    return &m_devices[static_cast<size_t>(i)];
}

void CapturePage::showError(const QString& text) {
    m_error->setText(text);
    m_error->setVisible(!text.isEmpty());
}

void CapturePage::clearError() { showError(QString()); }

void CapturePage::updateSourceUi() {
    const QString source = m_sourceCombo->currentData().toString();
    const bool network = source != QStringLiteral("device");
    const bool stream = source == QStringLiteral("udp") || source == QStringLiteral("tcp");
    const bool ndi = source == QStringLiteral("ndi");
    const bool l2 = source == QStringLiteral("l2");
    const bool win32 = source == QStringLiteral("win32");
    const bool dxgi = source == QStringLiteral("dxgi") || win32;
    m_dxgiNote->setText(win32?QStringLiteral("通过 Win32 / GDI 读取所选显示器中心区域，输出 BGR 画面；不需要采集卡。采集可见桌面，遮挡的窗口内容不会单独还原。"):
        QStringLiteral("直接读取显卡正在输出的画面，不需要采集卡，也不含鼠标指针。游戏请使用无边框窗口化；HDR 与旋转显示器暂不支持。"));
    m_streamRow->setVisible(stream);
    m_deviceApiRow->setVisible(!network);
    m_streamUrl->setEnabled(stream);
    m_ndiRow->setVisible(ndi);
    m_l2Row->setVisible(l2);
    m_l2Note->setVisible(l2);
    m_dxgiRow->setVisible(dxgi);
    m_dxgiNote->setVisible(dxgi);
    m_wgcRow->setVisible(source=="wgc");m_wgcNote->setVisible(source=="wgc");
    m_devCombo->setEnabled(!network);
    const MFDeviceInfo* selected = currentDevice();
    m_deviceApiCombo->setEnabled(!network &&
        !(selected && magewell::IsDeviceKey(selected->friendly_name)));
    m_refreshBtn->setEnabled(!network);
    m_fmtCombo->setEnabled(!network);
    const bool manual = manualMode() && !network;
    m_resCombo->setEnabled(!network && !manual);
    m_fpsCombo->setEnabled(!network && !manual);
    if (m_manualToggle) {
        m_manualToggle->setEnabled(!network);
        m_manualW->setEnabled(manual);
        m_manualH->setEnabled(manual);
        m_manualFps->setEnabled(manual);
    }
    m_gpuDecode->setEnabled(l2 || (!network &&
        !(currentDevice() && magewell::IsDeviceKey(currentDevice()->friendly_name))));
    updateCapabilitySummary();
}

void CapturePage::onDeviceApiChanged(int) {
    if (m_restoring || m_deviceApiCombo->currentIndex() < 0) return;
    ConfigManager::instance().setCaptureDeviceApi(m_deviceApiCombo->currentData().toString());
    clearError();
    refreshDevices();
}

void CapturePage::onSourceChanged(int) {
    if (m_restoring || m_sourceCombo->currentIndex() < 0) return;
    const QString source = m_sourceCombo->currentData().toString();
    auto& cfg = ConfigManager::instance();
    if (source == QStringLiteral("udp") || source == QStringLiteral("tcp")) {
        const QString prefix = source + QStringLiteral("://");
        if (!m_streamUrl->text().startsWith(prefix) ||
            !stream_capture::ValidateUrl(source.toStdString(),
                                         m_streamUrl->text().trimmed().toStdString()))
            m_streamUrl->setText(source == QStringLiteral("udp")
                ? QStringLiteral("udp://0.0.0.0:23000?fifo_size=500000&overrun_nonfatal=1")
                : QStringLiteral("tcp://0.0.0.0:23000"));
        cfg.setCaptureStreamUrl(m_streamUrl->text().trimmed());
    }
    cfg.setCaptureSource(source);
    clearError();
    updateSourceUi();
    if (source == QStringLiteral("device")) refreshDevices();
    if (source == QStringLiteral("ndi")) refreshNdiSources();
    if (source == QStringLiteral("l2")) refreshL2Devices();
    if (source == QStringLiteral("dxgi") || source == QStringLiteral("win32")) refreshDxgiOutputs();
    if (source == QStringLiteral("wgc")) refreshWgcTargets();
}

void CapturePage::onStreamUrlEdited() {
    const QString source = m_sourceCombo->currentData().toString();
    if (source != QStringLiteral("udp") && source != QStringLiteral("tcp")) return;
    const QString url = m_streamUrl->text().trimmed();
    std::string reason;
    if (!stream_capture::ValidateUrl(source.toStdString(), url.toStdString(), &reason)) {
        showError(QStringLiteral("接收地址无效：%1").arg(QString::fromStdString(reason)));
        return;
    }
    ConfigManager::instance().setCaptureStreamUrl(url);
    clearError();
    updateSourceUi();
}

void CapturePage::refreshDevices() {
    if (m_sourceCombo->currentData().toString() != QStringLiteral("device")) {
        updateSourceUi();
        return;
    }
    const bool prevRestoring = m_restoring;
    m_restoring = true;

    struct RestoreGuard {
        bool& flag;
        bool  prev;
        ~RestoreGuard() { flag = prev; }
    } restoreGuard{ m_restoring, prevRestoring };

    QString want = m_devCombo->currentIndex() >= 0
        ? m_devCombo->currentData().toString()
        : ConfigManager::instance().captureDevice();
    if (want.isEmpty())
        want = ConfigManager::instance().captureDevice();

    const auto api = ConfigManager::instance().captureDeviceApi();
    std::string hwsError;
    if (api == QStringLiteral("hws")) {
        m_devices = hws_capture::EnumerateDevices(hwsError);
    } else {
        m_devices = api == QStringLiteral("dshow")
            ? capture_card::ProbeDirectShow() : capture_card::ProbeMediaFoundation();
        for (const auto& sdk : magewell::EnumerateDevices()) {
            MFDeviceInfo d;
            d.index = -1;
            d.name = sdk.name;
            d.friendly_name = sdk.key;
            d.caps_probed = true;
            if (sdk.signal_width > 0 && sdk.signal_height > 0) {
                MFCapability cap;
                cap.format = "SDK BGR24";
                cap.width = sdk.signal_width;
                cap.height = sdk.signal_height;
                cap.fps = {sdk.signal_fps > 0 ? sdk.signal_fps : 60};
                cap.supported = true;
                d.caps.push_back(std::move(cap));
            }
            m_devices.push_back(std::move(d));
        }
    }

    {
        QSignalBlocker block(m_devCombo);
        m_devCombo->clear();
        for (const auto& d : m_devices)
            m_devCombo->addItem(QString::fromStdString(d.name),
                                QString::fromStdString(d.friendly_name));
    }

    if (m_devices.empty()) {
        showError(hwsError.empty()
            ? QStringLiteral("没有检测到任何视频采集设备。请确认采集卡已经插好、驱动正常。")
            : QStringLiteral("创世 SDK 加载或枚举失败（%1）。").arg(QString::fromStdString(hwsError)));
        m_devCombo->setCurrentIndex(-1);
        rebuildFormatCombo();
        return;
    }

    const int idx = m_devCombo->findData(want);
    if (want.isEmpty()) {
        m_devCombo->setCurrentIndex(-1);
        clearError();
    } else if (idx < 0) {
        m_devCombo->setCurrentIndex(-1);
        showError(api == QStringLiteral("hws") || want.startsWith(QStringLiteral("hws:"))
            ? QStringLiteral("当前接口未找到已保存的采集设备。请从列表选择设备。")
            : QStringLiteral("上次选择的采集卡「%1」当前不在线。请重新选择一张卡。").arg(want));
    } else {
        m_devCombo->setCurrentIndex(idx);
        clearError();
    }

    rebuildFormatCombo();
    const MFDeviceInfo* selected = currentDevice();
    m_gpuDecode->setEnabled(!(selected && magewell::IsDeviceKey(selected->friendly_name)));
    updateSourceUi();
}

void CapturePage::onNdiSourceEdited() {
    if (m_restoring) return;
    const auto name = m_ndiSource->currentText().trimmed();
    if (name.contains('\n') || name.contains('\r')) {
        showError(QStringLiteral("NDI 源名不能包含换行。"));
        return;
    }
    ConfigManager::instance().setCaptureNdiSource(name);
    clearError();
}

void CapturePage::onL2DeviceChanged(int) {
    if (m_restoring || m_l2Device->currentIndex() < 0) return;
    ConfigManager::instance().setCaptureL2Device(m_l2Device->currentData().toString());
    clearError();
}

void CapturePage::refreshL2Devices() {
    const QString stored = ConfigManager::instance().captureL2Device();
    std::string error;
    const auto adapters = l2_capture::EnumerateAdapters(error);
    QSignalBlocker blocker(m_l2Device);
    m_l2Device->clear();
    QString selectedMac;
    int linkUpCount = 0;
    int onlyLinkUpIdx = -1;
    for (const auto& a : adapters) {
        m_l2Device->addItem(QString::fromStdString(a.label), QString::fromStdString(a.deviceName));
        if (a.linkUp) {
            ++linkUpCount;
            onlyLinkUpIdx = m_l2Device->count() - 1;
        }
    }
    int index = stored.isEmpty() ? -1 : m_l2Device->findData(stored);
    if (index < 0 && !stored.isEmpty()) {
        m_l2Device->addItem(QStringLiteral("未找到已保存网卡 · ") + stored, stored);
        index = m_l2Device->count() - 1;
    } else if (index < 0 && linkUpCount == 1 && onlyLinkUpIdx >= 0) {
        index = onlyLinkUpIdx;
        ConfigManager::instance().setCaptureL2Device(m_l2Device->itemData(index).toString());
    } else if (index < 0 && m_l2Device->count() > 0) {
        index = 0;
    }
    if (index >= 0) {
        m_l2Device->setCurrentIndex(index);
        if (index < static_cast<int>(adapters.size()))
            selectedMac = QString::fromStdString(adapters[static_cast<size_t>(index)].mac);
    }
    if (!selectedMac.isEmpty()) {
        m_l2Note->setText(QStringLiteral(
            "直接用 Npcap 监听网卡原始帧（EtherType 0x88B5），无需经 ThornForwarder UDP 中转；\n"
            "当前所选网卡 MAC：%1（请填到 Thorn 发送端「副机 MAC」）。支持带 VLAN 标签帧。").arg(selectedMac));
    } else {
        m_l2Note->setText(QStringLiteral(
            "直接用 Npcap 监听网卡原始帧（EtherType 0x88B5），无需经 ThornForwarder UDP 中转；\n"
            "发送端「副机 MAC」需填接收网卡的 MAC，并安装 Npcap（勾选 WinPcap API 兼容模式）。"));
    }
    if (m_sourceCombo->currentData().toString() != QStringLiteral("l2")) return;
    if (!error.empty()) showError(QString::fromStdString(error));
    else if (adapters.empty()) showError(QStringLiteral("未枚举到可用于 L2 监听的网卡，请检查 Npcap 安装与网卡绑定。"));
    else clearError();
}

void CapturePage::refreshNdiSources() {
    if (m_ndiSearching) return;
    m_ndiSearching = true;
    m_ndiRefresh->setEnabled(false);
    m_ndiRefresh->setText(QStringLiteral("发现中…"));
    struct Result { std::vector<std::string> names; std::string error; };
    auto result = std::make_shared<Result>();
    auto* worker = QThread::create([result] {
        try { result->names = ndi_capture::Discover(5000, result->error); }
        catch (const std::exception& e) { result->error = e.what(); }
    });
    connect(worker, &QThread::finished, this, [this, result] {
        m_ndiSearching = false;
        m_ndiRefresh->setEnabled(true);
        m_ndiRefresh->setText(QStringLiteral("发现源（%1）").arg(result->names.size()));
        std::cout << "[NDI] Discovery finished: " << result->names.size() << " source(s)";
        if (!result->error.empty()) std::cout << " | " << result->error;
        std::cout << std::endl;
        for (const auto& name : result->names) std::cout << "[NDI] Source: " << name << std::endl;
        const auto selected = m_ndiSource->currentText();
        QSignalBlocker blocker(m_ndiSource);
        m_ndiSource->clear();
        for (const auto& name : result->names) m_ndiSource->addItem(QString::fromStdString(name));
        const bool chooseOnlySource = selected.trimmed().isEmpty() && result->names.size() == 1;
        m_ndiSource->setCurrentText(chooseOnlySource
            ? QString::fromStdString(result->names.front()) : selected);
        if (m_sourceCombo->currentData().toString() != QStringLiteral("ndi")) return;
        if (chooseOnlySource) onNdiSourceEdited();
        if (!result->error.empty()) showError(QString::fromStdString(result->error));
        else if (result->names.empty()) showError(QStringLiteral("未发现 NDI 源。请启动发射端，并检查两端防火墙和局域网连接。"));
        else clearError();
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void CapturePage::onDxgiOutputChanged(int) {
    if (m_restoring || m_dxgiOutput->currentIndex() < 0) return;
    ConfigManager::instance().setCaptureDxgiOutput(m_dxgiOutput->currentData().toString());
    clearError();
}

// Listing monitors is quick (no device is opened), so it runs on the GUI thread.
void CapturePage::refreshDxgiOutputs() {
    const QString stored = ConfigManager::instance().captureDxgiOutput();
    std::string error;
    const auto outputs = m_sourceCombo->currentData().toString()=="win32"
        ?win32_capture::EnumerateOutputs(error):dxgi_capture::EnumerateOutputs(error);
    QSignalBlocker blocker(m_dxgiOutput);
    m_dxgiOutput->clear();
    m_dxgiOutput->addItem(QStringLiteral("主显示器（自动）"), QString());
    int number = 0;
    for (const auto& output : outputs) {
        ++number;
        QString label = QStringLiteral("显示器 %1 · %2×%3").arg(number).arg(output.width).arg(output.height);
        if (output.primary) label += QStringLiteral(" · 主显示器");
        if (output.rotated) label += QStringLiteral(" · 已旋转，不支持");
        label += QStringLiteral(" · ") + QString::fromStdString(output.deviceName);
        m_dxgiOutput->addItem(label, QString::fromStdString(output.deviceName));
    }
    int index = m_dxgiOutput->findData(stored);
    if (index < 0) { // keep the saved choice visible even while that monitor is unplugged
        m_dxgiOutput->addItem(QStringLiteral("未连接 · ") + stored, stored);
        index = m_dxgiOutput->count() - 1;
    }
    m_dxgiOutput->setCurrentIndex(index);
    if (m_sourceCombo->currentData().toString() != QStringLiteral("dxgi") && m_sourceCombo->currentData().toString() != "win32") return;
    if (!error.empty()) showError(QString::fromStdString(error));
    else if (outputs.empty()) showError(QStringLiteral("没有找到可截取的显示器。"));
    else clearError();
}

void CapturePage::onDeviceChanged(int) {
    if (m_sourceCombo->currentData().toString() != QStringLiteral("device")) return;
    const MFDeviceInfo* dev = currentDevice();
    const bool sdk = dev && magewell::IsDeviceKey(dev->friendly_name);
    m_gpuDecode->setEnabled(!sdk);
    if (sdk)
        ConfigManager::instance().setCaptureDevice(
            QString::fromStdString(dev->friendly_name));
    updateSourceUi();
    rebuildFormatCombo();
    if (manualMode()) applySelectionToConfig();
}

void CapturePage::rebuildFormatCombo() {
    const MFDeviceInfo* dev = currentDevice();

    {
        QSignalBlocker b1(m_fmtCombo), b2(m_resCombo), b3(m_fpsCombo);
        m_fmtCombo->clear();
        m_resCombo->clear();
        m_fpsCombo->clear();
    }

    if (!dev) {
        updateCapabilitySummary();
        return;
    }

    if (dev->caps.empty() && !magewell::IsDeviceKey(dev->friendly_name))
        showError(QStringLiteral("采集卡能力读取失败：%1。请点击右侧刷新重试。")
                  .arg(QString::fromStdString(mfcap::Describe(*dev))));

    for (const auto& f : mfcap::Formats(*dev))
        m_fmtCombo->addItem(QString::fromStdString(f));

    const QString want = ConfigManager::instance().captureFormat();
    int fi = m_fmtCombo->findText(want);
    if (fi < 0 && (magewell::IsDeviceKey(dev->friendly_name) ||
                   ConfigManager::instance().captureDeviceApi() == QStringLiteral("hws"))
        && m_fmtCombo->count() > 0)
        fi = 0;
    m_fmtCombo->setCurrentIndex(fi);

    if (fi < 0 && !want.isEmpty() && m_fmtCombo->count() > 0) {
        showError(QStringLiteral(
            "采集卡不支持配置里的像素格式「%1」, 请从下面的选项里重新选择。")
            .arg(want));
    } else if (fi >= 0) {
        clearError();
    }

    rebuildResolutionCombo();
}

void CapturePage::onFormatChanged(int) { rebuildResolutionCombo(); }

bool CapturePage::manualMode() const {
    return m_manualToggle && m_manualToggle->isChecked();
}

void CapturePage::rebuildResolutionCombo() {
    const MFDeviceInfo* dev = currentDevice();
    const QString fmt = m_fmtCombo->currentIndex() >= 0 ? m_fmtCombo->currentText()
                                                       : QString();

    {
        QSignalBlocker b2(m_resCombo), b3(m_fpsCombo);
        m_resCombo->clear();
        m_fpsCombo->clear();
    }

    if (manualMode()) {
        // 手动指定时，列表只做参考，不覆盖配置里的手填值
        updateCapabilitySummary();
        return;
    }

    if (!dev || fmt.isEmpty()) {
        updateCapabilitySummary();
        return;
    }

    const auto res = mfcap::Resolutions(*dev, fmt.toStdString());
    for (const auto& wh : res)
        m_resCombo->addItem(QStringLiteral("%1 × %2").arg(wh.first).arg(wh.second),
                            QPoint(wh.first, wh.second));

    const auto& cfg = ConfigManager::instance();
    int ri = -1;
    for (int i = 0; i < m_resCombo->count(); ++i) {
        const QPoint p = m_resCombo->itemData(i).toPoint();
        if (p.x() == cfg.captureWidth() && p.y() == cfg.captureHeight()) { ri = i; break; }
    }
    m_resCombo->setCurrentIndex(ri);
    if (ri < 0 && m_resCombo->count() > 0)
        m_resCombo->setCurrentIndex(0);

    rebuildFpsCombo();
}

void CapturePage::onResolutionChanged(int) { rebuildFpsCombo(); }

void CapturePage::rebuildFpsCombo() {
    const MFDeviceInfo* dev = currentDevice();
    const QString fmt = m_fmtCombo->currentIndex() >= 0 ? m_fmtCombo->currentText()
                                                       : QString();
    const QPoint res = m_resCombo->currentIndex() >= 0
        ? m_resCombo->currentData().toPoint() : QPoint(0, 0);

    {
        QSignalBlocker b3(m_fpsCombo);
        m_fpsCombo->clear();
    }

    if (manualMode()) {
        updateCapabilitySummary();
        return;
    }

    if (!dev || fmt.isEmpty() || res.x() <= 0) {
        updateCapabilitySummary();
        return;
    }

    for (int f : mfcap::FpsList(*dev, fmt.toStdString(), res.x(), res.y()))
        m_fpsCombo->addItem(QStringLiteral("%1 fps").arg(f), f);

    const int want = ConfigManager::instance().captureFps();
    int fi = m_fpsCombo->findData(want);
    if (fi < 0 && m_fpsCombo->count() > 0)
        fi = m_fpsCombo->count() - 1;
    m_fpsCombo->setCurrentIndex(fi);

    if (fi >= 0)
        applySelectionToConfig();

    updateCapabilitySummary();
}

void CapturePage::onFpsChanged(int) {
    applySelectionToConfig();
}

void CapturePage::applySelectionToConfig() {
    if (m_restoring) return;
    if (m_sourceCombo->currentData().toString() != QStringLiteral("device")) return;

    const MFDeviceInfo* dev = currentDevice();
    if (!dev) return;
    if (m_fmtCombo->currentIndex() < 0) return;

    auto& cfg = ConfigManager::instance();

    if (manualMode()) {
        const int w   = m_manualW->value();
        const int h   = m_manualH->value();
        const int fps = m_manualFps->value();
        cfg.setCaptureManual(true);
        cfg.setCaptureDevice(m_devCombo->currentData().toString());
        cfg.setCaptureFormat(m_fmtCombo->currentText());
        cfg.setCaptureWidth(w);
        cfg.setCaptureHeight(h);
        cfg.setCaptureFps(fps);
        if (mfcap::Validate(*dev, m_fmtCombo->currentText().toStdString(), w, h, fps)) {
            clearError();
        } else {
            showError(QStringLiteral(
                "手动指定 %1 %2×%3@%4fps：设备能力列表里没有这个组合，采集时会直接向设备申请。"
                "设备拒绝时可在日志中查看错误码。")
                .arg(m_fmtCombo->currentText()).arg(w).arg(h).arg(fps));
        }
        updateCapabilitySummary();
        return;
    }

    if (m_resCombo->currentIndex() < 0) return;
    if (m_fpsCombo->currentIndex() < 0) return;

    const QString fmt = m_fmtCombo->currentText();
    const QPoint res = m_resCombo->currentData().toPoint();
    const int fps = m_fpsCombo->currentData().toInt();

    if (!mfcap::Validate(*dev, fmt.toStdString(), res.x(), res.y(), fps)) {
        showError(QStringLiteral(
            "内部错误: 选中的组合 %1 %2×%3@%4fps 未通过设备能力校验。")
            .arg(fmt).arg(res.x()).arg(res.y()).arg(fps));
        return;
    }

    cfg.setCaptureManual(false);
    cfg.setCaptureDevice(m_devCombo->currentData().toString());
    cfg.setCaptureFormat(fmt);
    cfg.setCaptureWidth(res.x());
    cfg.setCaptureHeight(res.y());
    cfg.setCaptureFps(fps);
    clearError();
}

void CapturePage::updateCapabilitySummary() {
    if(m_sourceCombo->currentData().toString()=="win32") {
        m_capSummary->setText(QStringLiteral("Win32 / GDI：读取所选显示器的可见桌面，按检测尺寸中心裁切。"));
        m_recommend->setText(QStringLiteral("输出跟随检测分辨率，支持多显示器及旋转桌面。帧率受桌面合成和 GDI 复制速度影响。"));return;
    }
    if(m_sourceCombo->currentData().toString()=="wgc"){
        m_capSummary->setText(QStringLiteral("WGC：捕获所选窗口或屏幕，保留最新帧并中心裁切。"));
        m_recommend->setText(QStringLiteral("窗口被遮挡时通常可继续获取内容；最小化、受保护内容或独占全屏可能停止更新。HDR 建议切换 SDR。窗口标题变化时仅在程序与窗口类唯一匹配时恢复。"));return;
    }
    if (m_sourceCombo->currentData().toString() == QStringLiteral("ndi")) {
        m_capSummary->setText(QStringLiteral("NDI 高带宽接收；自动重连，丢弃积压旧帧，输出中心裁切画面。"));
        m_recommend->setText(QStringLiteral("发送区域设为 %1、帧率设为 240。加密模式先在 NDI 环境界面以“接收电脑”用途配置对端，再点击“发现源”，程序会按发送端 IP 查询。支持 DXGI RGB 和 UYVY。")
            .arg(ConfigManager::instance().detectionResolution()));
        return;
    }
    if (m_sourceCombo->currentData().toString() == QStringLiteral("l2")) {
        m_capSummary->setText(QStringLiteral("Thorn L2 以太网直收（EtherType 0x88B5）：直接重组 JPEG 分片并送入解码，无中间转发进程。"));
        m_recommend->setText(QStringLiteral("Thorn 发送端模式选 L2，分辨率设为 %1×%1、质量 85；本机打开「GPU 解码」即可使用 nvJPEG 直接解码输出至 TensorRT。")
            .arg(ConfigManager::instance().detectionResolution()));
        return;
    }
    if (m_sourceCombo->currentData().toString() == QStringLiteral("dxgi")) {
        m_capSummary->setText(QStringLiteral("DXGI 屏幕截图：读取所选显示器的桌面画面，输出中心裁切画面。"));
        m_recommend->setText(QStringLiteral("检测分辨率 %1×%1，取显示器正中心。游戏请用无边框窗口化；独占全屏、HDR 与旋转显示器可能无法截取。")
            .arg(ConfigManager::instance().detectionResolution()));
        return;
    }
    if (m_sourceCombo->currentData().toString() != QStringLiteral("device")) {
        m_capSummary->setText(QStringLiteral("等待网络视频流；使用 FFmpeg 解码后输出中心裁切画面。"));
        m_recommend->setText(QStringLiteral("发送端使用 MPEG-TS 视频流，接收端地址与端口按上方设置。"));
        return;
    }
    const MFDeviceInfo* dev = currentDevice();
    const auto& cfg = ConfigManager::instance();

    if (!dev) {
        m_capSummary->setText(QStringLiteral("—"));
        m_recommend->setText(QStringLiteral("—"));
        return;
    }

    if (magewell::IsDeviceKey(dev->friendly_name) && dev->caps.empty())
        m_capSummary->setText(QStringLiteral("美乐威 SDK 已识别设备；当前无锁定的视频信号。"));
    else
        m_capSummary->setText(QStringLiteral("%1：%2")
            .arg(cfg.captureDeviceApi() == QStringLiteral("hws") ? QStringLiteral("创世 HWS SDK")
                : cfg.captureDeviceApi() == QStringLiteral("dshow") ? QStringLiteral("DirectShow")
                : QStringLiteral("Media Foundation"))
            .arg(QString::fromStdString(mfcap::Describe(*dev))));

    const int side = cfg.detectionResolution();

    std::string rf, why;
    int rw = 0, rh = 0, rffps = 0;
    if (manualMode())
        m_recommend->setText(QStringLiteral(
            "手动指定 %1 %2×%3@%4fps：不在设备能力列表内。采集启动时按这个组合直接向设备申请，"
            "设备拒绝时日志里会给出它的错误码；检测仍取实际协商画面的中心 %5×%5。")
            .arg(cfg.captureFormat()).arg(cfg.captureWidth()).arg(cfg.captureHeight())
            .arg(cfg.captureFps()).arg(side));
    else if (magewell::IsDeviceKey(dev->friendly_name) && !dev->caps.empty())
        m_recommend->setText(QStringLiteral("SDK 读取当前输入信号，并直接输出中心 %1×%1 BGR 图像。")
                             .arg(side));
    else if (mfcap::PickBest(*dev, side, side, 240, rf, rw, rh, rffps, &why))
        m_recommend->setText(QString::fromStdString(why));
    else
        m_recommend->setText(QStringLiteral("该设备没有可用于采集的组合。"));
}

void CapturePage::onLoadConfig() {
    auto& cfg = ConfigManager::instance();

    m_gpuDecode->setChecked(cfg.captureGpuDecode());
    {QSignalBlocker a(m_nv12Direct),b(m_crosshairOverlap);
        m_nv12Direct->setChecked(cfg.captureNv12Direct());
        m_crosshairOverlap->setChecked(cfg.crosshairInferenceOverlap());}

    {
        QSignalBlocker blocker(m_deviceApiCombo);
        const int apiIndex = m_deviceApiCombo->findData(cfg.captureDeviceApi());
        m_deviceApiCombo->setCurrentIndex(apiIndex >= 0 ? apiIndex : 0);
    }

    m_restoring = true;
    {
        QSignalBlocker blocker(m_sourceCombo);
        const int sourceIndex = m_sourceCombo->findData(cfg.captureSource());
        m_sourceCombo->setCurrentIndex(sourceIndex >= 0 ? sourceIndex : 0);
    }
    m_streamUrl->setText(cfg.captureStreamUrl());
    m_ndiSource->setCurrentText(cfg.captureNdiSource());
    if (m_manualToggle) {
        QSignalBlocker block(m_manualToggle);
        m_manualToggle->setChecked(cfg.captureManual());
        if (cfg.captureWidth() > 0)  m_manualW->setValue(cfg.captureWidth());
        if (cfg.captureHeight() > 0) m_manualH->setValue(cfg.captureHeight());
        if (cfg.captureFps() > 0)    m_manualFps->setValue(cfg.captureFps());
    }
    refreshDevices();
    m_restoring = false;
    updateSourceUi();
    if (cfg.captureSource() == QStringLiteral("ndi")) refreshNdiSources();
    if (cfg.captureSource() == QStringLiteral("l2")) refreshL2Devices();
    if (cfg.captureSource() == QStringLiteral("dxgi") || cfg.captureSource() == QStringLiteral("win32")) refreshDxgiOutputs();
    if (cfg.captureSource() == QStringLiteral("wgc")) refreshWgcTargets();
}
void CapturePage::refreshWgcTargets(){
    const QSignalBlocker block(m_wgcTarget);const auto wanted=ConfigManager::instance().captureWgcTarget();
    m_wgcTarget->clear();m_wgcTarget->addItem(QStringLiteral("默认显示器"),QString());
    for(const auto& t:wgc_capture::EnumerateTargets())m_wgcTarget->addItem(QString::fromStdString(t.label),QString::fromStdString(t.id));
    int index=m_wgcTarget->findData(wanted);if(index<0&&!wanted.isEmpty()){m_wgcTarget->addItem(QStringLiteral("已保存对象（当前未找到）"),wanted);index=m_wgcTarget->count()-1;}
    m_wgcTarget->setCurrentIndex(std::max(0,index));
}
