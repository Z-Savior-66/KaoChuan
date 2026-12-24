#include "pages/HardwarePage.h"

#include "Apotheosis.h"
#include "mouse/cpbox_driver.h"
#include "mouse/pna_driver.h"
#include "mouse/oliverbox_driver.h"
#include "mouse/ferrum_driver.h"
// ★ Apotheosis.h 只前置声明 JanusDriver; 这里要调 janusDriver->isOpen() /
//   connection()，必须有完整定义。
#include "mouse/janus_driver.h"
#include "janus/janus_serial.h"
#include "mouse/dhzbox_driver.h"
#include "runtime/config_snapshot.h"
#include "config/ConfigManager.h"
#include "widgets/CardWidget.h"
#include "widgets/FormKit.h"
#include "hardware/HardwareActions.h"
#include "hardware/SecondaryBoxWidget.h"
#include "hardware/JanusBaudCombo.h"
#include <QHostAddress>

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QSignalBlocker>
#include "config/config_bridge.h"
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QPushButton>
#include <QScrollArea>
#include <QSettings>
#include <QSpinBox>
#include <QStackedWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <mutex>

// 串口枚举用的原生 API。放在 Qt 头之后包含, 避免 windows.h 的宏污染 Qt/标准库。
// (工程已在 CMake 里全局定义 WIN32_LEAN_AND_MEAN 与 NOMINMAX)
#ifdef _WIN32
#  include <windows.h>
#  include <setupapi.h>
#  include <initguid.h>
#  include <devguid.h>
#endif

#include "mouse/Makcu.h"
#include "mouse/MakcuNew.h"
#include "mouse/kmboxNetConnection.h"
#include "mouse/windows_driver.h"

namespace {

QString zh(const char* text)
{
    return QString::fromUtf8(text);
}

// ── 输入方式 ──────────────────────────────────────────────────────────────
//
// MAKCU      : 纯 ASCII 鼠标固件。可单独用, 也可加一台键盘硬件 -> hybrid。
// MAKCUNEW   : 二进制鼠标固件(与键盘那台同协议), 双硬件由 WrappedMakcuNewDriver 处理。
// KMBOXNET   : 网络盒子。
// PNA        : P&A PRO, USB 串口控制通道(Windows 下依赖 CH347 驱动)。
// JANUS      : 自研板 YD-WCHV4X7-KIT-002, 走网口或 CH346C 串口。
//
// ★ 这里、输入方式下拉的 item 顺序、m_deviceStack 的页面顺序, 三者必须逐项对齐 ——
//   索引即"当前是哪套硬件", 对不上就会选中错误的面板。新增只能追加在最后,
//   否则老配置里存的下标含义全变。
//   ★ JANUS 追加在最后(下标 9), 同时要在 m_deviceStack 末尾补一个对应页面。
constexpr const char* kInputMethodIds[] = {"MAKCU", "MAKCUNEW", "KMBOXNET", "FERRUM", "DHZBOX_MINI", "WINDOWS", "CAT", "CPBOX", "PNA", "JANUS", "OLIVERBOX"};
constexpr int kInputMethodCount = sizeof(kInputMethodIds) / sizeof(kInputMethodIds[0]);
// JANUS 在 kInputMethodIds 里的下标（追加在最后）。用具名常量而不是散落的 9：
// 这个下标同时决定"选中哪一页"和"哪一套控件"，写错就会选到别的硬件面板。
constexpr int IDX_JANUS = 9;
constexpr int IDX_OLIVERBOX = 10;

// ── 串口枚举 ──────────────────────────────────────────────────────────────
//
// The registry name is the COM alias; SetupAPI adds present PnP ports and the
// same device name that Windows shows in Device Manager.
QStringList enumerateComPorts(QMap<QString, QString>& deviceNames)
{
    QStringList out;
#ifdef Q_OS_WIN
    HKEY hKey = nullptr;
    if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DEVICEMAP\\SERIALCOMM",
                      0, KEY_READ, &hKey) == ERROR_SUCCESS)
    {
        char valueName[256];
            char data[256]{};
        DWORD index = 0;
        for (;;)
        {
            DWORD valueNameSize = sizeof(valueName);
            DWORD dataSize      = sizeof(data) - 1;
            DWORD dataType      = 0;

            const LONG r = RegEnumValueA(hKey, index++, valueName, &valueNameSize,
                                         nullptr, &dataType,
                                         reinterpret_cast<BYTE*>(data), &dataSize);
            if (r == ERROR_NO_MORE_ITEMS) break;
            if (r == ERROR_SUCCESS && dataType == REG_SZ)
            {
                const QString name = QString::fromLatin1(data).trimmed().toUpper();
                if (!name.isEmpty())
                    out << name;
            }
        }
        RegCloseKey(hKey);
    }

    const HDEVINFO devices = SetupDiGetClassDevsW(&GUID_DEVCLASS_PORTS, nullptr, nullptr, DIGCF_PRESENT);
    if (devices != INVALID_HANDLE_VALUE) {
        SP_DEVINFO_DATA device{};
        device.cbSize = sizeof(device);
        for (DWORD i = 0; SetupDiEnumDeviceInfo(devices, i, &device); ++i) {
            const HKEY key = SetupDiOpenDevRegKey(devices, &device, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_QUERY_VALUE);
            if (key == INVALID_HANDLE_VALUE) continue;
            wchar_t alias[64]{};
            DWORD size = sizeof(alias) - sizeof(wchar_t);
            const LONG status = RegGetValueW(key, nullptr, L"PortName", RRF_RT_REG_SZ, nullptr, alias, &size);
            RegCloseKey(key);
            if (status != ERROR_SUCCESS) continue;
            const QString port = QString::fromWCharArray(alias).trimmed().toUpper();
            bool portNumber = false;
            if (!port.startsWith(QStringLiteral("COM")) || port.mid(3).toUInt(&portNumber) == 0 || !portNumber) continue;
            out << port;
            const auto property = [&](DWORD id) {
                wchar_t value[256]{};
                return SetupDiGetDeviceRegistryPropertyW(devices, &device, id, nullptr,
                           reinterpret_cast<BYTE*>(value), sizeof(value) - sizeof(wchar_t), nullptr)
                    ? QString::fromWCharArray(value).trimmed() : QString();
            };
            QString label = property(SPDRP_FRIENDLYNAME);
            if (label.isEmpty()) label = port;
            const QString driver = property(SPDRP_SERVICE);
            if (!driver.isEmpty()) label += QStringLiteral(" · ") + driver;
            deviceNames.insert(port, label);
        }
        SetupDiDestroyDeviceInfoList(devices);
    }
#endif
    out.removeDuplicates();

    // 自然排序: COM2 要排在 COM10 前面(纯字典序会反过来)。
    const auto portNum = [](const QString& s) {
        int i = 0;
        while (i < s.size() && !s.at(i).isDigit()) ++i;
        return s.mid(i).toInt();
    };
    std::sort(out.begin(), out.end(), [&](const QString& a, const QString& b) {
        const int na = portNum(a), nb = portNum(b);
        return na != nb ? na < nb : a < b;
    });
    return out;
}

// 波特率候选档位。
//   MAKCU(SDK): 建链固定 115200, 成功后 SDK 自己切高速; 这里选的是随后 setBaudRate 的目标。
//   MAKCUNEW  : 固件上电固定 115200, 由固件协商到目标速率。
constexpr int kBaudPresets[] = {
    115200, 921600, 1000000, 1500000, 2000000, 3000000, 4000000, 6000000
};

// P&A PRO 的档位表【不能复用】上面的 kBaudPresets:
// 它不认 921600/1500000/3000000/6000000, 却支持 500000 与 8000000。
// 选到设备不认的速率会直接不响应, 因此单独一张表、单独建一条下拉。
constexpr int kPnaBaudPresets[] = {
    115200, 500000, 1000000, 2000000, 4000000, 8000000
};

// 串口下拉。真值放在 itemData 里 —— "未检测到"的保留项显示文本带后缀,
// 但取值必须干净, 否则会把后缀写进配置。
QComboBox* makePortCombo()
{
    auto* box = new QComboBox;
    box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    return box;
}

QComboBox* makeBaudCombo()
{
    auto* box = new QComboBox;
    for (int b : kBaudPresets)
        box->addItem(QString::number(b), b);
    return box;
}

// P&A PRO 专用: 只列它认的档位, 默认 115200。
QComboBox* makePnaBaudCombo()
{
    auto* box = new QComboBox;
    for (int b : kPnaBaudPresets)
        box->addItem(QString::number(b), b);
    return box;
}

// JANUS uses the intersection of the CH346 bridge and MCU UART rates.
QComboBox* makeJanusBaudCombo()
{
    auto* box = new QComboBox;
    for (unsigned b : janus::kSerialBaudPresets)
        box->addItem(QString::number(b), b);
    return box;
}

}

HardwarePage::HardwarePage(QWidget* parent)
    : QWidget(parent)
{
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

    auto* inputCard = new CardWidget(zh(u8"输入方式"), QStringLiteral("plug"));
    m_inputMethodCombo = new QComboBox;
    m_inputMethodCombo->addItems({
        QStringLiteral("MAKCU"),
        QStringLiteral("MAKCUNEW"),
        QStringLiteral("KMBOXNET")
        ,QStringLiteral("Ferrum")
        ,zh(u8"DHZBox Mini（网络）")
        ,zh(u8"Windows 原生输入（SendInput）")
        ,zh(u8"CAT（加密网络）")
        ,QStringLiteral("CPBOX")
        ,zh(u8"P&A PRO（PNA）")
        // ★ 必须与 kInputMethodIds 的第 10 项(下标 9)同序同下标:
        //   下拉只有 9 项时, 配置 input_method=JANUS 会落到"默认 0"上 ——
        //   界面显示 MAKCU、面板显示 MAKCU 参数, 而运行期用的是 JANUS。
        ,QStringLiteral("JANUS")
        ,QStringLiteral("Five Box")
    });
    inputCard->contentLayout()->addWidget(
        FormKit::fieldRow(zh(u8"方式"), m_inputMethodCombo));

    // 串口/波特率现在都是下拉。如果设备是插好之后才打开本界面的, 点这里重新枚举。
    {
        auto* refreshRow = new QHBoxLayout;
        m_refreshPortsBtn = new QPushButton(zh(u8"刷新串口列表"));
        FormKit::matchInputHeight(m_refreshPortsBtn, m_inputMethodCombo);
        m_refreshPortsBtn->setCursor(Qt::PointingHandCursor);
        refreshRow->addWidget(m_refreshPortsBtn);
        refreshRow->addStretch();
        inputCard->contentLayout()->addLayout(refreshRow);
    }
    layout->addWidget(inputCard);

    auto* statusCard = new CardWidget(zh(u8"连接状态"), QStringLiteral("wifi"));
    auto* statusRow = new QHBoxLayout;
    statusRow->setSpacing(8);
    m_statusDot = new QLabel(QString::fromUtf8(u8"●"));
    m_statusDot->setFixedWidth(20);
    statusRow->addWidget(m_statusDot);
    m_statusText = new QLabel;
    m_statusText->setWordWrap(true);
    m_statusText->setStyleSheet("font-size:13px;");
    statusRow->addWidget(m_statusText, 1);
    m_connectBtn = new QPushButton(zh(u8"连接鼠标"));
    m_connectBtn->setFixedHeight(28);
    m_connectBtn->setCursor(Qt::PointingHandCursor);
    m_connectBtn->setToolTip(zh(u8"只重连鼠标那台。键盘那台用下面键盘卡片里的按钮单独连。"));
    statusRow->addWidget(m_connectBtn);
    statusCard->contentLayout()->addLayout(statusRow);
    m_connectionResult = new QLabel;
    m_connectionResult->setWordWrap(true);
    m_connectionResult->setTextFormat(Qt::PlainText);
    statusCard->contentLayout()->addWidget(m_connectionResult);
    layout->addWidget(statusCard);

    auto* deviceCard = new CardWidget(zh(u8"设备参数"), QStringLiteral("adjustments"));
    m_deviceStack = new QStackedWidget;

    // ── 键盘硬件(第二台): 【共用一套控件】 ────────────────────────────────
    //
    // MAKCU(hybrid) 与 MAKCUNEW 两种方式都需要"接一台键盘硬件"这个开关, 且
    // 读写的是同一份配置 (makcu_new_port_kbd)。如果每个面板各建一套控件, 除了
    // 重复占内存, 更麻烦的是成员指针会被后建的覆盖 —— loadFieldsFromConfig 与
    // refreshStatus 只会操作最后一个, 前一个面板上的勾选就变成"点了没反应"。
    //
    // 因此这里只创建一次, 两个面板各自 addWidget 同一个 QWidget(同一父控件下
    // 一个 widget 只能在布局里出现一次, 所以用两个容器各放一份"行"不现实)——
    // 改用 QStackedWidget 天然只显示当前页, 同一实例加到两页会出问题。
    // 结论: 共用一个实例, 归属到 deviceStack 之外, 由 onInputMethodChanged
    // 控制其可见性, 面板内只放占位说明。
    auto ensureKbdWidgets = [this]() {
        if (m_kbdUnitEnabled) return;

        m_kbdUnitEnabled = new QCheckBox(zh(u8"接入键盘硬件(第二台)"));
        m_kbdUnitEnabled->setToolTip(zh(
            u8"勾选后键盘注入与自动急停走这一台;\n"
            u8"不勾选则键盘注入与自动急停不可用, 鼠标功能不受影响。"));

        m_kbdUnitPanel = new QWidget;
        auto* kbdPanel = new QVBoxLayout(m_kbdUnitPanel);
        kbdPanel->setContentsMargins(0, 0, 0, 0);
        kbdPanel->setSpacing(10);

        m_makcuNewPortKbd = makePortCombo();
        kbdPanel->addWidget(FormKit::fieldRow(zh(u8"串口"), m_makcuNewPortKbd));
        m_makcuNewBaudKbd = makeBaudCombo();
        kbdPanel->addWidget(FormKit::fieldRow(zh(u8"波特率"), m_makcuNewBaudKbd));
    };

    {
        auto* page = new QWidget;
        auto* panel = new QVBoxLayout(page);
        panel->setContentsMargins(0, 0, 0, 0);
        panel->setSpacing(10);

        // ---- 鼠标硬件 (官方 ASCII 固件) ----
        auto* mouseTitle = new QLabel(zh(u8"鼠标"));
        mouseTitle->setStyleSheet("font-weight:600; font-size:13px;");
        panel->addWidget(mouseTitle);

        m_makcuPort = makePortCombo();
        panel->addWidget(FormKit::fieldRow(zh(u8"串口"), m_makcuPort));
        m_makcuBaud = makeBaudCombo();
        panel->addWidget(FormKit::fieldRow(zh(u8"波特率"), m_makcuBaud));

        ensureKbdWidgets();
        m_deviceStack->addWidget(page);
    }

    {
        auto* page = new QWidget;
        auto* panel = new QVBoxLayout(page);
        panel->setContentsMargins(0, 0, 0, 0);
        panel->setSpacing(10);

        // ---- 鼠标硬件 ----
        // 位移 / 左右中键 / 滚轮 / 物理按键读取都走这台。
        auto* mouseTitle = new QLabel(zh(u8"鼠标"));
        mouseTitle->setStyleSheet("font-weight:600; font-size:13px;");
        panel->addWidget(mouseTitle);

        m_makcuNewPort = makePortCombo();
        panel->addWidget(FormKit::fieldRow(zh(u8"串口"), m_makcuNewPort));
        m_makcuNewBaud = makeBaudCombo();
        panel->addWidget(FormKit::fieldRow(zh(u8"波特率"), m_makcuNewBaud));

        ensureKbdWidgets();
        m_deviceStack->addWidget(page);
    }

    {
        auto* page = new QWidget;
        auto* panel = new QVBoxLayout(page);
        panel->setContentsMargins(0, 0, 0, 0);
        panel->setSpacing(10);
        m_kmboxNetIp = new QLineEdit;
        panel->addWidget(FormKit::fieldRow(zh(u8"盒子 IP"), m_kmboxNetIp));
        m_kmboxNetPort = new QLineEdit;
        panel->addWidget(FormKit::fieldRow(zh(u8"端口"), m_kmboxNetPort));
        m_kmboxNetUuid = new QLineEdit;
        m_kmboxNetUuid->setPlaceholderText(zh(u8"盒子屏幕上的 8 位十六进制 UUID"));
        panel->addWidget(FormKit::fieldRow(zh(u8"UUID（8 位十六进制）"), m_kmboxNetUuid));
        m_deviceStack->addWidget(page);
    }

    {
        auto* page = new QWidget;
        auto* panel = new QVBoxLayout(page);
        panel->setContentsMargins(0, 0, 0, 0);
        panel->setSpacing(10);
        m_ferrumPort = makePortCombo();
        m_ferrumBaud = makeBaudCombo();
        panel->addWidget(FormKit::fieldRow(zh(u8"Ferrum 串口"), m_ferrumPort));
        panel->addWidget(FormKit::fieldRow(zh(u8"目标波特率"), m_ferrumBaud));
        const QString ferrumHint = zh(u8"优先选择 Ferrum App 提供的虚拟串口（新版 Software API，支持键鼠）。直连 CP210x 为旧 Legacy API，仅支持鼠标，设备重上电后波特率为 115200。");
        page->setToolTip(ferrumHint);
        m_ferrumPort->setToolTip(ferrumHint);
        m_ferrumBaud->setToolTip(ferrumHint);
        m_deviceStack->addWidget(page);
    }

    {
        auto* page = new QWidget;
        auto* panel = new QVBoxLayout(page);
        panel->setContentsMargins(0, 0, 0, 0);
        panel->setSpacing(10);
        m_dhzboxIp = new QLineEdit;
        m_dhzboxPort = new QSpinBox;
        m_dhzboxPort->setRange(1, 65535);
        m_dhzboxKey = new QSpinBox;
        m_dhzboxKey->setRange(0, 255);
        panel->addWidget(FormKit::fieldRow(zh(u8"盒子 IP"), m_dhzboxIp));
        panel->addWidget(FormKit::fieldRow(zh(u8"端口"), m_dhzboxPort));
        panel->addWidget(FormKit::fieldRow(zh(u8"Rand 密钥"), m_dhzboxKey));
        const QString hint = zh(u8"DHZBox Mini 使用 UDP 发送，无需等待盒子响应即可发送。物理按键回读独立显示；瞄准热键需要收到接在盒子上的鼠标回报。");
        page->setToolTip(hint);
        m_dhzboxIp->setToolTip(hint);
        m_deviceStack->addWidget(page);
    }

    {
        auto* page = new QWidget;
        auto* panel = new QVBoxLayout(page);
        panel->setContentsMargins(0,0,0,0);
        page->setToolTip(zh(u8"无需外接硬件，瞄准与宏通过 Windows 系统接口发送键盘、鼠标和滚轮。输入作用于运行本程序的这台电脑。\n"
            u8"无需填写串口或网络参数。原生输入不支持屏蔽真实键盘；目标程序是否接受系统模拟输入取决于该程序。"));
        m_deviceStack->addWidget(page);
    }
    {
        auto* page = new QWidget;
        auto* panel = new QVBoxLayout(page);
        panel->setContentsMargins(0,0,0,0);
        panel->setSpacing(10);
        m_catIp = new QLineEdit;
        m_catPort = new QSpinBox; m_catPort->setRange(1,65535);
        m_catUuid = new QLineEdit; m_catUuid->setMaxLength(8);
        m_catUuid->setPlaceholderText(zh(u8"盒子上的 8 位十六进制 UUID"));
        m_catMonitorPort = new QSpinBox; m_catMonitorPort->setRange(1,65535);
        panel->addWidget(FormKit::fieldRow(zh(u8"CAT IP"),m_catIp));
        panel->addWidget(FormKit::fieldRow(zh(u8"命令端口"),m_catPort));
        m_catUuid->setPlaceholderText(zh(u8"1–8 位十六进制 UUID，可带 0x"));
        panel->addWidget(FormKit::fieldRow(zh(u8"UUID"),m_catUuid));
        panel->addWidget(FormKit::fieldRow(zh(u8"本机监听端口"),m_catMonitorPort));
        const QString catHint = zh(u8"UUID 按设备显示的十六进制数字填写；命令端口是盒子端口，监听端口是本机接收端口。两端口须不同且本机可用。支持键鼠按键、物理监听与按键屏蔽；当前协议未定义轴屏蔽和滚轮输出。");
        page->setToolTip(catHint);
        m_catUuid->setToolTip(catHint);
        m_deviceStack->addWidget(page);
    }
    {
        auto* page = new QWidget;
        auto* panel = new QVBoxLayout(page);
        panel->setContentsMargins(0, 0, 0, 0);
        panel->setSpacing(10);
        m_cpboxPort = makePortCombo();
        panel->addWidget(FormKit::fieldRow(zh(u8"CPBox 串口"), m_cpboxPort));
        const QString cpboxHint = zh(u8"通过官方 cpbox_mouse_dll.dll 接入，使用 115200 波特率和 20 ms 超时。把同架构 DLL 放在程序 exe 同目录。支持相对移动、左右键输出、五种鼠标键监听和 XY 轴屏蔽；不支持键盘输出、中键/侧键输出或滚轮输出。");
        page->setToolTip(cpboxHint);
        m_cpboxPort->setToolTip(cpboxHint);
        m_deviceStack->addWidget(page);
    }
    {
        auto* page = new QWidget;
        auto* panel = new QVBoxLayout(page);
        panel->setContentsMargins(0, 0, 0, 0);
        panel->setSpacing(10);
        m_pnaPort = makePortCombo();
        m_pnaBaud = makePnaBaudCombo();
        panel->addWidget(FormKit::fieldRow(zh(u8"P&A PRO 串口"), m_pnaPort));
        panel->addWidget(FormKit::fieldRow(zh(u8"波特率"), m_pnaBaud));
        const QString pnaHint = zh(u8"P&A PRO 走 USB 串口控制通道，Windows 下需要先装 CH347 驱动。"
            u8"连接会先按设备上电默认的 115200 建链，再用 .baud(rate) 握手切到所选档位"
            u8"（可选 115200 / 500000 / 1000000 / 2000000 / 4000000 / 8000000）；"
            u8"切速期间不要用官方升级工具或别的程序占着这只串口。");
        page->setToolTip(pnaHint);
        m_pnaPort->setToolTip(pnaHint);
        m_pnaBaud->setToolTip(pnaHint);
        m_deviceStack->addWidget(page);
    }

    {
        auto* page = new QWidget;
        auto* panel = new QVBoxLayout(page);
        panel->setContentsMargins(0,0,0,0); panel->setSpacing(10);
        m_janusTransport = new QComboBox;
        m_janusTransport->addItem(zh(u8"串口"), QStringLiteral("serial"));
        m_janusTransport->addItem(zh(u8"网络（UDP）"), QStringLiteral("udp"));
        panel->addWidget(FormKit::fieldRow(zh(u8"连接方式"), m_janusTransport));
        m_janusConnectionStack = new QStackedWidget;
        auto* serial = new QWidget; auto* serialLayout = new QVBoxLayout(serial);
        serialLayout->setContentsMargins(0,0,0,0);
        m_janusPort = makePortCombo(); m_janusBaud = makeJanusBaudCombo();
        serialLayout->addWidget(FormKit::fieldRow(zh(u8"控制串口"),m_janusPort));
        serialLayout->addWidget(FormKit::fieldRow(zh(u8"目标波特率"),m_janusBaud));
        m_janusBaud->setToolTip(zh(u8"连接时自动匹配当前波特率，再切换并验证目标值。默认 6,000,000，最高 10,000,000。v1.19 起验证失败自动恢复原速率；双串口同时使用需同值。"));
        auto* baudHint = new QLabel(zh(u8"自动匹配 → 切换目标速率 → 确认连接。固件 v1.19 起，切换未获确认会在约 3 秒后恢复原速率。"));
        baudHint->setWordWrap(true); serialLayout->addWidget(baudHint);
        m_janusConnectionStack->addWidget(serial);
        auto* network = new QWidget; auto* networkLayout = new QVBoxLayout(network);
        networkLayout->setContentsMargins(0,0,0,0);
        m_janusIp = new QLineEdit; m_janusIp->setPlaceholderText(QStringLiteral("192.168.7.2"));
        m_janusIpPort = new QSpinBox; m_janusIpPort->setRange(1,65535);
        networkLayout->addWidget(FormKit::fieldRow(zh(u8"板子 IP"),m_janusIp));
        networkLayout->addWidget(FormKit::fieldRow(zh(u8"UDP 端口"),m_janusIpPort));
        m_janusConnectionStack->addWidget(network); panel->addWidget(m_janusConnectionStack);
        auto* hint = new QLabel(zh(u8"先选择连接方式再连接。网络与串口的参数分别保留，切换后需要重新连接。工作模式、克隆和上报率在「Janus 控制」页设置。"));
        hint->setWordWrap(true); panel->addWidget(hint);
        auto* control = new QPushButton(zh(u8"打开 Janus 控制")); panel->addWidget(control);
        connect(control,&QPushButton::clicked,this,&HardwarePage::janusControlRequested);
        page->setToolTip(zh(u8"Janus 连接参数；运行参数位于监控右侧的 Janus 控制页。"));
        m_deviceStack->addWidget(page);
    }
    {
        auto* page = new QWidget;
        auto* panel = new QVBoxLayout(page);
        panel->setContentsMargins(0,0,0,0);
        panel->setSpacing(10);
        auto* note = new QLabel(zh(u8"接入 Five Box 的 C 口。R12 自动使用外部串口 MI_02，可与调度软件同时连接；旧版 C302 使用单串口。"));
        note->setWordWrap(true);
        panel->addWidget(note);
        m_deviceStack->addWidget(page);
    }
    deviceCard->contentLayout()->addWidget(m_deviceStack);
    layout->addWidget(deviceCard);

    // ── 键盘硬件卡片(共用, 在 deviceStack 之外) ──────────────────────────
    //
    // 放在 QStackedWidget 之外, 是因为 MAKCU(hybrid) 与 MAKCUNEW 两种方式共用
    // 同一份配置与同一套控件; 放进各自的页里就必须复制控件, 成员指针互相覆盖。
    // 它只对这两种方式有意义, KMBOXNET 下由 onInputMethodChanged 隐藏。
    m_kbdCard = new CardWidget(zh(u8"旧版 Makcu 键盘串口方案"), QStringLiteral("keyboard"));
    {
        auto* kbdLayout = m_kbdCard->contentLayout();

        const QString kbdHint = zh(
            u8"独立的一台硬件, 真实键盘插在它上面。键盘注入与自动急停的屏蔽命令都只走这台,"
            u8"因此不接它也不影响鼠标位移/按键/滚轮 —— 只是键盘功能不可用。");
        m_kbdCard->setToolTip(kbdHint);
        m_kbdUnitEnabled->setToolTip(kbdHint);

        kbdLayout->addWidget(m_kbdUnitEnabled);
        kbdLayout->addWidget(m_kbdUnitPanel);

        // ── 键盘独立连接状态 + 独立连接按钮 ─────────────────────────────
        //
        // 与鼠标分开: 两块板是各自独立的串口/固件, 一个连不上不该影响另一个的
        // 重连操作, 状态也必须能分别显示。原来只有一个总的"连接"按钮, 一旦
        // 键盘那台有问题, 用户无法判断是鼠标还是键盘挂了。
        auto* kbdStatusRow = new QHBoxLayout;
        kbdStatusRow->setSpacing(8);
        m_kbdStatusDot = new QLabel(QString::fromUtf8(u8"●"));
        m_kbdStatusDot->setFixedWidth(20);
        kbdStatusRow->addWidget(m_kbdStatusDot);
        m_kbdStatusText = new QLabel;
        m_kbdStatusText->setStyleSheet("font-size:13px;");
        kbdStatusRow->addWidget(m_kbdStatusText, 1);
        m_connectKbdBtn = new QPushButton(zh(u8"连接键盘"));
        m_connectKbdBtn->setFixedHeight(28);
        m_connectKbdBtn->setCursor(Qt::PointingHandCursor);
        kbdStatusRow->addWidget(m_connectKbdBtn);
        kbdLayout->addLayout(kbdStatusRow);
    }
    layout->addWidget(m_kbdCard);
    m_secondary=new SecondaryBoxWidget;layout->addWidget(m_secondary);

    // 顺序很重要: 先把串口列表灌进下拉, 再 loadFieldsFromConfig 去选中配置值。
    refreshPortLists();
    loadFieldsFromConfig();

    connect(m_inputMethodCombo, &QComboBox::currentIndexChanged,
            this, &HardwarePage::onInputMethodChanged);
    connect(m_refreshPortsBtn, &QPushButton::clicked, this, [this] {
        refreshPortLists();   // 只重灌下拉, 不自动重连(避免每次刷新都重开串口)
    });
    connect(m_makcuPort, &QComboBox::currentIndexChanged, this, [this](int) {
        ConfigManager::instance().setMakcuPort(comboText(m_makcuPort));
    });
    connect(m_makcuBaud, &QComboBox::currentIndexChanged, this, [this](int) {
        ConfigManager::instance().setMakcuBaudrate(comboNumber(m_makcuBaud));
    });
    connect(m_makcuNewPort, &QComboBox::currentIndexChanged, this, [this](int) {
        ConfigManager::instance().setMakcuNewPort(comboText(m_makcuNewPort));
    });
    connect(m_makcuNewBaud, &QComboBox::currentIndexChanged, this, [this](int) {
        ConfigManager::instance().setMakcuNewBaudrate(comboNumber(m_makcuNewBaud));
    });
    connect(m_makcuNewPortKbd, &QComboBox::currentIndexChanged, this, [this](int) {
        ConfigManager::instance().setMakcuNewPortKbd(comboText(m_makcuNewPortKbd));
    });
    connect(m_makcuNewBaudKbd, &QComboBox::currentIndexChanged, this, [this](int) {
        ConfigManager::instance().setMakcuNewBaudrateKbd(comboNumber(m_makcuNewBaudKbd));
    });
    // 勾选/取消"接入键盘硬件": 显示或隐藏下面的串口行, 并立即重连键盘那一台。
    connect(m_kbdUnitEnabled, &QCheckBox::toggled, this, [this](bool on) {
        m_kbdUnitPanel->setVisible(on);
        ConfigManager::instance().setMakcuNewPortKbd(on ? comboText(m_makcuNewPortKbd) : QString());
        reconnectKbdOnly();
    });
    connect(m_kmboxNetIp, &QLineEdit::textChanged, this, [](const QString& value) {
        ConfigManager::instance().setKmboxNetIp(value);
    });
    connect(m_kmboxNetPort, &QLineEdit::textChanged, this, [](const QString& value) {
        ConfigManager::instance().setKmboxNetPort(value);
    });
    connect(m_kmboxNetUuid, &QLineEdit::textChanged, this, [](const QString& value) {
        ConfigManager::instance().setKmboxNetUuid(value);
    });
    connect(m_ferrumPort, &QComboBox::currentIndexChanged, this, [this](int) {
        ConfigManager::instance().setFerrumPort(comboText(m_ferrumPort));
    });
    connect(m_ferrumBaud, &QComboBox::currentIndexChanged, this, [this](int) {
        ConfigManager::instance().setFerrumBaudrate(comboNumber(m_ferrumBaud));
    });
    connect(m_cpboxPort, &QComboBox::currentIndexChanged, this, [this](int) {
        ConfigManager::instance().setCpboxPort(comboText(m_cpboxPort));
    });
    connect(m_pnaPort, &QComboBox::currentIndexChanged, this, [this](int) {
        ConfigManager::instance().setPnaPort(comboText(m_pnaPort));
    });
    connect(m_pnaBaud, &QComboBox::currentIndexChanged, this, [this](int) {
        ConfigManager::instance().setPnaBaudrate(comboNumber(m_pnaBaud));
    });
    connect(m_janusTransport,&QComboBox::currentIndexChanged,this,[this](int index){
        m_janusConnectionStack->setCurrentIndex(index);
        ConfigManager::instance().setJanusTransport(m_janusTransport->currentData().toString());
    });
    connect(m_janusIp,&QLineEdit::textChanged,this,[](const QString& v){ConfigManager::instance().setJanusIp(v.trimmed());});
    connect(m_janusIpPort,&QSpinBox::valueChanged,this,[](int v){ConfigManager::instance().setJanusIpPort(v);});
    connect(m_janusPort,&QComboBox::currentIndexChanged,this,[this](int){ConfigManager::instance().setJanusPort(comboText(m_janusPort));});
    connect(m_janusBaud,&QComboBox::currentIndexChanged,this,[this](int){ConfigManager::instance().setJanusBaudrate(comboNumber(m_janusBaud));});
    connect(m_dhzboxIp, &QLineEdit::textChanged, this, [](const QString& v) { ConfigManager::instance().setDhzboxIp(v); });
    connect(m_dhzboxPort, &QSpinBox::valueChanged, this, [](int v) { ConfigManager::instance().setDhzboxPort(v); });
    connect(m_dhzboxKey, &QSpinBox::valueChanged, this, [](int v) { ConfigManager::instance().setDhzboxKey(v); });
    connect(m_catIp, &QLineEdit::textChanged, this, [](const QString& v) { ConfigManager::instance().setCatIp(v); });
    connect(m_catPort, &QSpinBox::valueChanged, this, [](int v) { ConfigManager::instance().setCatPort(v); });
    connect(m_catUuid, &QLineEdit::textChanged, this, [](const QString& v) { ConfigManager::instance().setCatUuid(v); });
    connect(m_catMonitorPort, &QSpinBox::valueChanged, this, [](int v) { ConfigManager::instance().setCatMonitorPort(v); });
    // 两个独立按钮: 鼠标一台、键盘一台, 互不影响。
    connect(m_connectBtn, &QPushButton::clicked, this, &HardwarePage::reconnectMouseOnly);
    connect(m_connectKbdBtn, &QPushButton::clicked, this, &HardwarePage::reconnectKbdOnly);

    connect(&ConfigManager::instance(), &ConfigManager::configLoaded,
            this, &HardwarePage::loadFieldsFromConfig);

    auto& actions=HardwareActions::instance();
    connect(&actions,&HardwareActions::busyChanged,this,[this](bool){refreshStatus();});
    connect(&actions,&HardwareActions::started,this,[this](const QString& label){
        if(label==zh(u8"连接硬件")){m_connectionResult->setStyleSheet({});m_connectionResult->setText(zh(u8"正在连接，请稍候…"));}
    });
    connect(&actions,&HardwareActions::finished,this,[this](const QString& label,bool ok,const QString& message){
        if(label==zh(u8"连接硬件")){m_connectionResult->setStyleSheet(ok ? "" : "color:#c62828;");m_connectionResult->setText(message);}
        refreshStatus();
    });
    m_statusTimer = new QTimer(this);
    m_statusTimer->setInterval(2000);
    connect(m_statusTimer, &QTimer::timeout, this, &HardwarePage::refreshStatus);
    m_statusTimer->start();

    refreshStatus();
    layout->addStretch();
}

void HardwarePage::updateKbdCardVisibility(int methodIndex)
{
    // 键盘硬件只在 MAKCU(hybrid) 与 MAKCUNEW 下有意义:
    //   · MAKCU    -> WrappedHybridDriver(鼠标 ASCII + 键盘二进制)
    //   · MAKCUNEW -> WrappedMakcuNewDriver(两台同为二进制)
    // KMBOXNET 走网络盒子, 没有"第二台串口"的概念。
    const bool supportsKbd = (methodIndex == 0 || methodIndex == 1);
    if (m_kbdCard)
        m_kbdCard->setVisible(supportsKbd);
}

void HardwarePage::loadFieldsFromConfig()
{
    auto& cm = ConfigManager::instance();
    const QString method = cm.inputMethod();
    int index = 0;
    if (method == QStringLiteral("MAKCUNEW")) index = 1;
    else if (method == QStringLiteral("KMBOXNET")) index = 2;
    else if (method == QStringLiteral("FERRUM")) index = 3;
    else if (method == QStringLiteral("DHZBOX_MINI")) index = 4;
    else if (method == QStringLiteral("WINDOWS")) index = 5;
    else if (method == QStringLiteral("CAT")) index = 6;
    else if (method == QStringLiteral("CPBOX")) index = 7;
    else if (method == QStringLiteral("PNA")) index = 8;
    // ★ 下标必须与 kInputMethodIds / m_deviceStack 逐项对齐(见文件头注释)。
    //   漏掉这一行 = 配置里存的是 JANUS、界面却选中 MAKCU 面板。
    else if (method == QStringLiteral("JANUS")) index = 9;
    else if (method == QStringLiteral("OLIVERBOX")) index = IDX_OLIVERBOX;

    m_inputMethodCombo->blockSignals(true);
    m_inputMethodCombo->setCurrentIndex(index);
    m_deviceStack->setCurrentIndex(index);
    m_inputMethodCombo->blockSignals(false);
    m_inputMethodCombo->setToolTip(m_deviceStack->currentWidget()->toolTip());
    updateKbdCardVisibility(index);

    // 下拉按【值】选中, 不按文本 —— "未检测到"的保留项显示文本带后缀, 与配置值不同。
    const auto selectByValue = [](QComboBox* box, const QVariant& value) {
        if (!box) return;
        QSignalBlocker block(box);          // 加载时不触发回写
        const int idx = box->findData(value);
        box->setCurrentIndex(idx >= 0 ? idx : 0);
    };

    selectByValue(m_makcuPort, cm.makcuPort());
    selectByValue(m_makcuBaud, cm.makcuBaudrate());
    selectByValue(m_makcuNewPort, cm.makcuNewPort());
    selectByValue(m_makcuNewBaud, cm.makcuNewBaudrate());
    selectByValue(m_makcuNewPortKbd, cm.makcuNewPortKbd());
    selectByValue(m_makcuNewBaudKbd, cm.makcuNewBaudrateKbd());
    selectByValue(m_ferrumPort, cm.ferrumPort());
    selectByValue(m_ferrumBaud, cm.ferrumBaudrate());
    selectByValue(m_cpboxPort, cm.cpboxPort());
    selectByValue(m_pnaPort, cm.pnaPort());
    selectByValue(m_pnaBaud, cm.pnaBaudrate());
    selectByValue(m_janusPort, cm.janusPort().trimmed().toUpper());
    selectJanusBaud(m_janusBaud, static_cast<unsigned>(cm.janusBaudrate()));
    // 有端口即视为"接了键盘硬件"。空端口表示没有第二台 -> 不勾选, 面板隐藏。
    {
        const bool on = !cm.makcuNewPortKbd().isEmpty();
        QSignalBlocker block(m_kbdUnitEnabled);   // 加载时不触发重连
        m_kbdUnitEnabled->setChecked(on);
        m_kbdUnitPanel->setVisible(on);
    }
    m_kmboxNetIp->setText(cm.kmboxNetIp());
    m_kmboxNetPort->setText(cm.kmboxNetPort());
    m_kmboxNetUuid->setText(cm.kmboxNetUuid());
    m_dhzboxIp->setText(cm.dhzboxIp());
    m_dhzboxPort->setValue(cm.dhzboxPort());
    m_catIp->setText(cm.catIp());
    {
        const QSignalBlocker a(m_janusTransport),b(m_janusIp),c(m_janusIpPort);
        m_janusTransport->setCurrentIndex(cm.janusTransport()==QStringLiteral("udp") ? 1 : 0);
        m_janusConnectionStack->setCurrentIndex(m_janusTransport->currentIndex());
        m_janusIp->setText(cm.janusIp());
        m_janusIpPort->setValue(cm.janusIpPort());
    }
    m_catPort->setValue(cm.catPort());
    m_catUuid->setText(cm.catUuid());
    m_catMonitorPort->setValue(cm.catMonitorPort());
    m_dhzboxKey->setValue(cm.dhzboxKey());
}

QString HardwarePage::comboText(const QComboBox* box)
{
    if (!box) return QString();
    const QVariant v = box->currentData();
    return v.isValid() ? v.toString() : box->currentText();
}

int HardwarePage::comboNumber(const QComboBox* box)
{
    if (!box) return 0;
    bool ok = false;
    const int n = (box->currentData().isValid() ? box->currentData() : box->currentText())
                      .toString().toInt(&ok);
    return ok ? n : 0;
}

void HardwarePage::refreshPortLists()
{
    QMap<QString, QString> deviceNames;
    const QStringList ports = enumerateComPorts(deviceNames);

    // 灌一个串口下拉: 首项空(=不配置), 然后列出检测到的口, 最后把"配置里有但当前
    // 没检测到"的值也补上 —— 否则设备没插时打开界面, 会把用户配好的串口冲成空。
    const auto fill = [&](QComboBox* box, const QString& configured) {
        if (!box) return;
        const QString keep = configured.isEmpty() ? comboText(box) : configured;

        QSignalBlocker block(box);
        box->clear();
        box->addItem(zh(u8"(不配置)"), QString());
        for (const QString& p : ports) {
            const auto name = (box == m_janusPort || box == m_pnaPort) ? deviceNames.value(p) : QString();
            box->addItem(name.isEmpty() ? p : name, p);
        }

        if (!keep.isEmpty() && box->findData(keep) < 0)
            box->addItem(keep + zh(u8"  (未检测到)"), keep);

        const int idx = box->findData(keep);
        box->setCurrentIndex(idx >= 0 ? idx : 0);
    };

    auto& cm = ConfigManager::instance();
    fill(m_makcuPort,       cm.makcuPort());
    fill(m_makcuNewPort,    cm.makcuNewPort());
    fill(m_makcuNewPortKbd, cm.makcuNewPortKbd());
    fill(m_ferrumPort, cm.ferrumPort());
    fill(m_cpboxPort, cm.cpboxPort());
    fill(m_pnaPort, cm.pnaPort());
    fill(m_janusPort, cm.janusPort().trimmed().toUpper());

    // 波特率: 档位是固定的, 但配置值可能不在档位里(手改过 ini) —— 补进去, 避免被冲掉。
    const auto ensureBaud = [&](QComboBox* box, int value) {
        if (!box || value <= 0) return;
        QSignalBlocker block(box);
        if (box->findData(value) < 0)
            box->addItem(QString::number(value), value);
    };
    ensureBaud(m_makcuBaud,        cm.makcuBaudrate());
    ensureBaud(m_makcuNewBaud,     cm.makcuNewBaudrate());
    ensureBaud(m_makcuNewBaudKbd,  cm.makcuNewBaudrateKbd());
    ensureBaud(m_ferrumBaud, cm.ferrumBaudrate());
    // PNA 的档位表与通用表不同, 手改的 ini 值同样要保下来(可能不在 kPnaBaudPresets 里)。
    ensureBaud(m_pnaBaud, cm.pnaBaudrate());
}

void HardwarePage::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    refreshPortLists();
}

void HardwarePage::onInputMethodChanged(int index)
{
    m_deviceStack->setCurrentIndex(index);
    m_inputMethodCombo->setToolTip(m_deviceStack->currentWidget()->toolTip());
    updateKbdCardVisibility(index);
    if (index >= 0 && index < kInputMethodCount)
        ConfigManager::instance().setInputMethod(QString::fromLatin1(kInputMethodIds[index]));
    reconnectDevice();
}

void HardwarePage::syncConfigToRuntime()
{
    ConfigBridge::instance().syncToRuntime();
}

void HardwarePage::useSecondaryJanusNetworkTarget(const QString& ip,int port){m_secondary->useNetworkTarget(ip,port);}

void HardwarePage::useJanusNetworkTarget(const QString& ip,int port)
{
    auto& cm=ConfigManager::instance();
    cm.setInputMethod(QStringLiteral("JANUS"));cm.setJanusTransport(QStringLiteral("udp"));
    cm.setJanusIp(ip);cm.setJanusIpPort(port);
    refreshPortLists();loadFieldsFromConfig();refreshStatus();
    m_connectionResult->setText(zh(u8"已填入盒子的新网络地址，请点击连接 Janus。此操作没有修改电脑网卡设置。"));
}

void HardwarePage::reconnectDevice() { beginReconnect(0); }
void HardwarePage::reconnectMouseOnly() { beginReconnect(1); }
void HardwarePage::reconnectKbdOnly() { beginReconnect(2); }

void HardwarePage::beginReconnect(int scope)
{
    if (HardwareActions::instance().busy()) return;
    auto& cm=ConfigManager::instance();
    if(scope!=2 && cm.inputMethod()==QStringLiteral("JANUS")) {
        QString error;
        if(cm.janusTransport()==QStringLiteral("udp")) {
            const QHostAddress address(cm.janusIp().trimmed());
            if(address.protocol()!=QAbstractSocket::IPv4Protocol || address.isNull())
                error=zh(u8"请填写有效的板子 IPv4 地址。");
        } else if(cm.janusPort().trimmed().isEmpty()) {
            refreshPortLists();
            error = m_janusPort->count() > 1 ? zh(u8"请选择 Janus 控制串口，再点击连接。")
                : zh(u8"Windows 未检测到控制串口。请检查 Janus 控制口数据线，并在设备管理器核对 CH346 驱动。");
        }
        if(!error.isEmpty()) {m_connectionResult->setStyleSheet("color:#c62828;");m_connectionResult->setText(error);return;}
    }
    syncConfigToRuntime();
    runtime_config::publish();
    HardwareActions::instance().run(zh(u8"连接硬件"),[scope]{
        if(scope==0){createInputDevices();assignInputDevices();}
        else if(scope==1)reconnectMouseDevice();
        else reconnectKeyboardDevice();
        input_method_changed.store(false);
        if (scope!=2 && runtime_config::read()->input_method=="OLIVERBOX") {
            std::shared_ptr<mouse_driver::IDriver> driver;
            { std::lock_guard lock(inputDeviceMutex); driver=oliverBoxDriver; }
            if (!driver || !driver->isOpen())
                return HardwareActions::Result{false,driver?QString::fromStdString(driver->lastError()):zh(u8"C 口连接未建立")};
            return HardwareActions::Result{true,zh(u8"OliverBox Five C 口已就绪，请在被控电脑验证键鼠输出。")};
        }
        if(scope!=2 && runtime_config::read()->input_method=="JANUS") {
            std::shared_ptr<mouse_driver::JanusDriver> driver;std::string error;
            {std::lock_guard<std::mutex> lock(inputDeviceMutex);driver=janusDriver;error=janusLastError;}
            if(!driver || !driver->isOpen())return HardwareActions::Result{false,zh(u8"Janus 连接失败：")+QString::fromStdString(error)};
            janus::VersionInfo version;
            if(!driver->connection()->queryVersion(version,500))return HardwareActions::Result{false,zh(u8"通道已打开，但板子没有有效回复。请核对连接方式、IP／控制串口和波特率。")};
            if(!error.empty())return HardwareActions::Result{false,QString::fromStdString(error)};
            if (!driver->usesUdp()) {
                const auto detected = driver->detectedSerialBaud();
                const auto current = driver->serialBaud();
                if(!driver->serialFallbackMessage().empty())
                    return HardwareActions::Result{true,zh(u8"Janus 以已验证的 %1 连接。\n").arg(current)+
                        QString::fromStdString(driver->serialFallbackMessage())};
                return HardwareActions::Result{true, detected == current
                    ? zh(u8"Janus 已连接，当前波特率 %1（已验证）。").arg(current)
                    : zh(u8"Janus 已自动匹配 %1，并切换到 %2（已验证）。").arg(detected).arg(current)};
            }
            return HardwareActions::Result{true,zh(u8"Janus 已连接并收到板子版本回复。运行参数与实际状态请打开 Janus 控制页查看。")};
        }
        return HardwareActions::Result{true,zh(u8"连接尝试已结束，请查看实际连接状态。")};
    });
}

extern MakcuConnection* makcuSerial;
extern MakcuNewConnection* makcuNewSerial;
extern MakcuNewConnection* makcuNewSerialKbd;
extern KmboxNetConnection* kmboxNetSerial;
extern std::shared_ptr<mouse_driver::CpboxDriver> cpboxDriver;
extern std::string cpboxLastError;
extern std::shared_ptr<mouse_driver::IDriver> pnaDriver;
extern std::string pnaLastError;

void HardwarePage::refreshStatus()
{
    const int idx = m_inputMethodCombo ? m_inputMethodCombo->currentIndex() : 0;
    std::unique_lock<std::mutex> deviceLock(inputDeviceMutex,std::try_to_lock);
    if(!deviceLock.owns_lock()) return;

    bool pointerExists = false;
    bool connected = false;
    QString deviceName;

    switch (idx)
    {
    case 0:
    {
        // MAKCU = 官方 ASCII 鼠标固件。填了键盘口则进入【混合模式】:
        // 鼠标走 MakcuConnection(ASCII), 键盘走 MakcuNewConnection(二进制)。
        deviceName = QStringLiteral("MAKCU");
        pointerExists = (makcuSerial != nullptr);
        connected = pointerExists && makcuSerial->isOpen();

        const bool wantKbd = !ConfigManager::instance().makcuNewPortKbd().isEmpty();
        if (connected && makcuNewSerialKbd != nullptr && makcuNewSerialKbd->isOpen())
            deviceName += zh(u8"(混合模式: 鼠标 ASCII + 键盘二进制)");
        else if (connected && wantKbd)
            deviceName += zh(u8"(仅鼠标) — 键盘那台未连上, 键盘注入与自动急停不可用");
        else if (connected && !wantKbd)
            deviceName += zh(u8"(仅鼠标) — 未接键盘硬件");
        break;
    }
    case 1:
    {
        deviceName = QStringLiteral("MAKCUNEW");
        pointerExists = (makcuNewSerial != nullptr);
        connected = pointerExists && makcuNewSerial->isOpen();
        // 键盘硬件(第二台)是【可选】的: 接了就报"鼠标+键盘", 没接就只报"鼠标"。
        // 不接键盘硬件时键盘注入与自动急停不可用, 但鼠标功能完全不受影响 ——
        // 状态文字要说清这一点, 否则用户会以为设备坏了。
        const bool wantKbd = !ConfigManager::instance().makcuNewPortKbd().isEmpty();
        if (connected && makcuNewSerialKbd != nullptr && makcuNewSerialKbd->isOpen())
            deviceName += zh(u8"(鼠标 + 键盘)");
        else if (connected && wantKbd)
            deviceName += zh(u8"(仅鼠标) — 键盘那台未连上, 键盘注入与自动急停不可用");
        else if (connected && !wantKbd)
            deviceName += zh(u8"(仅鼠标) — 未接键盘硬件");
        break;
    }
    case 2:
        deviceName = QStringLiteral("KMBOXNET");
        pointerExists = (kmboxNetSerial != nullptr);
        connected = pointerExists && kmboxNetSerial->isOpen();
        break;
    case 3:
        deviceName = QStringLiteral("Ferrum");
        pointerExists = ferrumDriver != nullptr;
        connected = pointerExists && ferrumDriver->isOpen();
        break;
    case 4:
        deviceName = zh(u8"DHZBox Mini");
        pointerExists = dhzboxDriver != nullptr;
        connected = pointerExists && dhzboxDriver->isOpen();
        break;
    case 6:
        deviceName = QStringLiteral("CAT");
        pointerExists = catDriver != nullptr;
        connected = pointerExists && catDriver->isOpen();
        break;
    case 7:
        deviceName = QStringLiteral("CPBox");
        pointerExists = cpboxDriver != nullptr;
        connected = pointerExists && cpboxDriver->isOpen();
        break;
    case 8:
        deviceName = zh(u8"P&A PRO");
        pointerExists = pnaDriver != nullptr;
        connected = pointerExists && pnaDriver->isOpen();
        break;
    case 9:
        deviceName = QStringLiteral("JANUS");
        pointerExists = janusDriver != nullptr;
        connected = pointerExists && janusDriver->isOpen();
        break;
    case IDX_OLIVERBOX:
        deviceName = QStringLiteral("OliverBox Five");
        pointerExists = oliverBoxDriver != nullptr;
        connected = pointerExists && oliverBoxDriver->isOpen();
        break;
    case 5:
        deviceName = zh(u8"Windows 原生输入");
        pointerExists = windowsDriver != nullptr;
        connected = pointerExists && windowsDriver->isOpen();
        break;
    default:
        deviceName = zh(u8"未知");
        break;
    }

    if (connected) {
        const auto* dhz = idx == 4 ? dynamic_cast<mouse_driver::DhzboxMiniDriver*>(dhzboxDriver.get()) : nullptr;
        const bool dhzConfirmed = dhz && dhz->deviceConfirmed();
        QString color = QStringLiteral("#22C55E");
        m_statusDot->setStyleSheet("color:" + color + "; font-size:16px;");
        QString status = idx == 4
            ? (dhzConfirmed ? zh(u8" — UDP 发送就绪；按键回读已确认")
                            : zh(u8" — UDP 发送就绪（无需响应）；按键回读未确认"))
            : zh(u8" — 已连接");
        if (dhz && !dhz->monitorAvailable()) status += zh(u8"；物理按键监听不可用");
        if (dhz && dhz->monitorAvailable() && !dhzConfirmed)
            status += zh(u8"\n按键回报监听端口：%1；注册尝试：%2 次（自动重试）。请核对盒子 IP / Port / Rand，并允许本程序通过防火墙。").arg(dhz->monitorPort()).arg(dhz->monitorRegistrationAttempts());
        if (dhz) status += zh(u8"\n键盘发送：已接通（键盘宏 / 31）；当前官方 Mini 协议仅定义鼠标监听，未确认键盘监听与急停屏蔽。");
        if (dhz && !dhz->lastError().empty()) status += zh(u8"；") + QString::fromStdString(dhz->lastError());
        if (idx == 3) status += (ferrumDriver->capabilities() & mouse_driver::kCapKeyboard)
            ? zh(u8"（Software API，键鼠）") : zh(u8"（Legacy API，仅鼠标）");
        if (idx == 3) if (auto* fe=dynamic_cast<mouse_driver::FerrumDriver*>(ferrumDriver.get()))
            status += QStringLiteral("\n") + QString::fromUtf8(fe->keyboardReadStatus().c_str());
        if (idx == 5) {
            status = zh(u8" — 系统接口就绪");
            if (!windowsDriver->lastError().empty()) status += zh(u8"；") + QString::fromStdString(windowsDriver->lastError());
        }
        if (idx == 7) status += zh(u8"（官方 SDK）");
        if (idx == IDX_OLIVERBOX) {
            const auto* oliver=dynamic_cast<mouse_driver::OliverBoxDriver*>(oliverBoxDriver.get());
            const bool mouseReady=oliver&&oliver->physicalMouseAvailable();
            status=zh(u8" — C 口发送就绪");
            status+=mouseReady?zh(u8"；D 口实体鼠标回报已接通"):zh(u8"；等待 D 口实体鼠标回报");
            status+=oliver&&oliver->physicalKeyboardAvailable()
                ?zh(u8"；E 口键盘回报已接通"):zh(u8"；E 口键盘回报未就绪");
            if(!mouseReady) {
                color=QStringLiteral("#F59E0B");
                m_statusDot->setStyleSheet("color:#F59E0B;font-size:16px;");
            }
        }
        if (idx == IDX_JANUS) {
            // 把实际端点打出来(udp 192.168.7.2:17890 / COM4@6000000):
            // Show the actual active endpoint rather than the edited configuration.
            const auto diag=janusDriver->connection()->diag();
            if(!diag.linkUp) {
                color=QStringLiteral("#F59E0B");
                status=zh(u8" — 尚未确认板子回复，请重新连接");
                m_statusDot->setStyleSheet("color:#F59E0B;font-size:16px;");
            }
            status += zh(u8"（控制通道");
            if (janusDriver) {
                if (auto* conn = janusDriver->connection()) {
                    const QString endpoint = QString::fromUtf8(conn->endpointName());
                    if (!endpoint.isEmpty()) status += zh(u8"，") + endpoint;
                }
            }
            status += zh(u8"）");
            if(janusDriver) {
                const int usb=janusDriver->usbOutputState();
                if(janusDriver->firmwareApi())status += QStringLiteral(" · API %1").arg(janusDriver->firmwareApi());
                status += usb<0 ? zh(u8" · USB 输出待确认") : usb ? zh(u8" · USB 输出已枚举") : zh(u8" · USB 输出未枚举");
                status += janusDriver->connection()->pushValid() ? zh(u8" · 按键回读就绪") : zh(u8" · 等待按键回读");
                if(!janusDriver->serialFallbackMessage().empty())
                    status += QStringLiteral("\n")+zh(u8"当前使用已验证的 %1 波特率。 ").arg(janusDriver->serialBaud())+
                              QString::fromStdString(janusDriver->serialFallbackMessage());
            }
            if(!janusLastError.empty())status+=QStringLiteral("\n")+QString::fromStdString(janusLastError);
        }
        if (idx == 8) {
            status += zh(u8"（串口控制通道，键鼠 + 物理回读）");
            // 握手里 .version() 是身份闸门: 能读到固件版本就说明控制通道确实
            // 按 P&A 协议应答了, 而不是"串口打开了但对面是别的东西"。
            if (auto* pna = dynamic_cast<mouse_driver::PnaDriver*>(pnaDriver.get())) {
                const std::string version = pna->firmwareVersion();
                if (!version.empty())
                    status += zh(u8"，固件 ") + QString::fromStdString(version);
                // 链路速率显示的是【实际生效】的值(.baud 握手的结果), 不是配置值:
                // 选了高速档却停在 115200(切速没成)时, 只有这里是能看出来的。
                const unsigned int linkBaud = pna->linkBaudrate();
                if (linkBaud > 0)
                    status += zh(u8"，链路 ") + QString::number(linkBaud);
            }
        }
        if (idx == 2 && kmboxNetSerial) {
            if (!kmboxNetSerial->linkHealthy()) {
                color = QStringLiteral("#F59E0B");
                m_statusDot->setStyleSheet("color:#F59E0B; font-size:16px;");
                status = zh(u8" — 转发无回执，正在自动重连…");
            } else if (kmboxNetSerial->monitorHasReport()) {
                status += zh(u8"；物理监听端口 %1 已接通").arg(kmboxNetSerial->monitorPort());
            } else if (kmboxNetSerial->monitorActive()) {
                status += zh(u8"；物理监听端口 %1（等待回报）").arg(kmboxNetSerial->monitorPort());
            } else {
                status += zh(u8"；物理监听未就绪");
            }
            if (!kmboxNetSerial->maskSupported()) {
                status += zh(u8"（当前转发端不支持屏蔽指令，已自动跳过）");
            }
        }
        m_statusText->setText(deviceName + status);
        m_statusText->setStyleSheet("color:" + color + "; font-size:13px;");
        m_connectBtn->setText(zh(u8"重连鼠标"));
    } else {
        m_statusDot->setStyleSheet("color:#EF4444; font-size:16px;");
        if (idx == 2 && !kmboxNetLastError.empty())
            m_statusText->setText(deviceName + zh(u8" — 连接失败: ")
                                  + QString::fromStdString(kmboxNetLastError));
        else if (idx == 3 && !ferrumLastError.empty())
            m_statusText->setText(deviceName + zh(u8" — 连接失败: ")
                                  + QString::fromStdString(ferrumLastError));
        else if (idx == 6 && !catLastError.empty())
            m_statusText->setText(deviceName + zh(u8" — 连接失败: ") + QString::fromStdString(catLastError));
        else if (idx == 4 && !dhzboxLastError.empty())
            m_statusText->setText(deviceName + zh(u8" — 初始化失败: ")
                                  + QString::fromStdString(dhzboxLastError));
        else if (idx == 7 && !cpboxLastError.empty())
            m_statusText->setText(deviceName + zh(u8" — 连接失败: ")
                                  + QString::fromStdString(cpboxLastError));
        else if (idx == 8 && !pnaLastError.empty())
            // PNA 的失败原因很具体(未填串口 / 不支持的波特率 / 收不到 .version() /
            // 进不了 debug_control), 直接透出来, 比笼统的"连接失败"有用得多。
            m_statusText->setText(deviceName + zh(u8" — ") + QString::fromStdString(pnaLastError));
        else if (idx == IDX_OLIVERBOX && oliverBoxDriver)
            m_statusText->setText(deviceName + zh(u8" — ") + QString::fromStdString(oliverBoxDriver->lastError()));
        else if (idx == IDX_JANUS && !janusLastError.empty())
            // JANUS 同理: 失败原因具体到"无效的板子 IP / bind 失败 / 打开串口失败 /
            // 按键推送订阅失败(板子无应答)" —— 这些正是现场最需要看到的信息。
            m_statusText->setText(deviceName + zh(u8" — ") + QString::fromStdString(janusLastError));
        else
            m_statusText->setText(deviceName + (pointerExists
                ? zh(u8" — 连接失败(检查IP/端口/UUID或串口号)")
                : zh(u8" — 未初始化")));
        m_statusText->setStyleSheet("color:#EF4444; font-size:13px;");
        m_connectBtn->setText(zh(u8"连接鼠标"));
    }
    if (idx == 5) {
        m_connectBtn->setText(zh(u8"重新初始化"));
        if (pointerExists && !connected) m_statusText->setText(deviceName + zh(u8" — ") + QString::fromStdString(windowsDriver->lastError()));
    }

    // ── 键盘那台的状态, 独立显示在键盘卡片里 ─────────────────────────────
    //
    // 与鼠标完全分开: 两块板是独立串口/固件, 必须能单独看出是哪一台没连上。
    // 之前只有一个总状态, 键盘挂了也只会显示在鼠标那一行上, 无法区分。
    if (m_kbdStatusText)
    {
        const QString kbdPort = ConfigManager::instance().makcuNewPortKbd();
        const bool kbdConfigured = !kbdPort.isEmpty();
        const bool kbdOpen = (makcuNewSerialKbd != nullptr) && makcuNewSerialKbd->isOpen();

        if (kbdOpen)
        {
            m_kbdStatusDot->setStyleSheet("color:#22C55E; font-size:16px;");
            m_kbdStatusText->setText(kbdPort + zh(u8" — 已连接"));
            m_kbdStatusText->setStyleSheet("color:#22C55E; font-size:13px;");
            m_connectKbdBtn->setText(zh(u8"重连键盘"));
            m_connectKbdBtn->setEnabled(true);
        }
        else if (kbdConfigured)
        {
            m_kbdStatusDot->setStyleSheet("color:#EF4444; font-size:16px;");
            m_kbdStatusText->setText(kbdPort + zh(u8" — 连接失败(检查串口号/供电)"));
            m_kbdStatusText->setStyleSheet("color:#EF4444; font-size:13px;");
            m_connectKbdBtn->setText(zh(u8"连接键盘"));
            m_connectKbdBtn->setEnabled(true);
        }
        else
        {
            m_kbdStatusDot->setStyleSheet("color:#9CA3AF; font-size:16px;");
            m_kbdStatusText->setText(zh(u8"未配置串口 — 勾选上面的开关并选串口"));
            m_kbdStatusText->setStyleSheet("color:#ABA697; font-size:13px;");
            m_connectKbdBtn->setText(zh(u8"连接键盘"));
            m_connectKbdBtn->setEnabled(false);
        }
    }

    m_kbdCard->setVisible((idx==0||idx==1)&&!runtime_config::read()->secondary_box.enabled);
    const bool busy=HardwareActions::instance().busy();
    m_inputMethodCombo->setEnabled(!busy);m_deviceStack->setEnabled(!busy);
    m_refreshPortsBtn->setEnabled(!busy);m_kbdUnitEnabled->setEnabled(!busy);m_kbdUnitPanel->setEnabled(!busy);
    m_connectBtn->setEnabled(!busy);m_connectKbdBtn->setEnabled(!busy && !ConfigManager::instance().makcuNewPortKbd().isEmpty());
    if(idx==IDX_JANUS) {
        m_connectBtn->setText(connected ? zh(u8"重新连接 Janus") : zh(u8"连接 Janus"));
        m_connectBtn->setToolTip(runtime_config::read()->secondary_box.enabled?zh(u8"连接鼠标主 Janus；键盘副盒子使用下方的独立连接。"):zh(u8"按所选的串口或网络方式连接 Janus，键鼠共用这条控制通道。"));
    } else if (idx==IDX_OLIVERBOX) {
        m_connectBtn->setText(connected?zh(u8"重新连接 OliverBox"):zh(u8"连接 OliverBox"));
        m_connectBtn->setToolTip(zh(u8"打开控制电脑上的 C 口，鼠标和键盘共用该 USB 通道。"));
    } else m_connectBtn->setToolTip(zh(u8"重连鼠标硬件；第二台键盘硬件使用独立按钮连接。"));
    if(busy)m_connectBtn->setText(zh(u8"处理中…"));
}
