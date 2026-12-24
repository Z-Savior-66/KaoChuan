#include "pages/JanusControlPage.h"
#include "config/ConfigManager.h"
#include "hardware/HardwareActions.h"
#include "hardware/JanusActions.h"
#include "hardware/JanusNetBridge.h"
#include "mouse/janus_driver.h"
#include "runtime/config_snapshot.h"
#include "mouse/device_operation.h"
#include "mouse/janus_settings.h"
#include "macro/macro_config.h"
#include <QApplication>
#include <QDateTime>
#include <QTimeZone>
#include "widgets/CardWidget.h"
#include "widgets/FormKit.h"
#include "widgets/GamepadTestWidget.h"
#include "widgets/GamepadMappingWidget.h"
#include <QDialog>
#include <QGridLayout>
#include <QTabWidget>
#include <QCheckBox>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>
#include <QSet>
#include <QStandardItemModel>
#include <mutex>
extern std::mutex inputDeviceMutex;
extern std::shared_ptr<mouse_driver::JanusDriver> janusDriver;
extern std::string janusLastError;
extern std::shared_ptr<mouse_driver::IDriver> secondaryInputDriver;
extern std::string secondaryInputLastError;

namespace {
QString zh(const char* s) { return QString::fromUtf8(s); }
using Result = HardwareActions::Result;
std::shared_ptr<mouse_driver::JanusDriver> roleDriver(bool secondary){return secondary?std::dynamic_pointer_cast<mouse_driver::JanusDriver>(secondaryInputDriver):janusDriver;}
std::string& roleError(bool secondary){return secondary?secondaryInputLastError:janusLastError;}



}

JanusControlPage::JanusControlPage(QWidget* parent) : QWidget(parent) {
    auto* outer = new QVBoxLayout(this); outer->setContentsMargins(0,0,0,0);
    auto* scroll = new QScrollArea; scroll->setWidgetResizable(true); scroll->setFrameShape(QFrame::NoFrame);
    m_target=new QComboBox;m_target->setObjectName("janusDeviceRole");
    m_target->addItem(zh(u8"鼠标主盒子"),false);m_target->addItem(zh(u8"键盘副盒子"),true);
    outer->insertWidget(0,FormKit::fieldRow(zh(u8"当前设置的盒子"),m_target));
    outer->addWidget(scroll);
    auto* content = new QWidget; scroll->setWidget(content);
    auto* layout = new QVBoxLayout(content); layout->setContentsMargins(16,16,16,16); layout->setSpacing(14);
    auto* status = new CardWidget(zh(u8"连接与板子当前状态"), QStringLiteral("plug"));
    auto* hint = new QLabel(zh(u8"在硬件页分别连接鼠标主盒子和键盘副盒子，再选择上方对应角色进行设置。两台 Janus 各自保存映射并各自输出一只手柄，游戏是否同时接收两只手柄需实测。"));
    hint->setWordWrap(true); status->contentLayout()->addWidget(hint);
    m_connection = new QLabel; m_connection->setWordWrap(true); status->contentLayout()->addWidget(m_connection);
    m_boardState=new QLabel(zh(u8"尚未读取板子状态；下面的选项是电脑中保存的待应用设置。"));
    m_boardState->setWordWrap(true);m_boardState->setTextFormat(Qt::PlainText);status->contentLayout()->addWidget(m_boardState);
    m_read = new QPushButton(zh(u8"刷新板子当前状态")); status->contentLayout()->addWidget(m_read);
    m_modeHotkey=new QComboBox;m_modeHotkey->addItem(zh(u8"未设置"),0);
    m_modeHotkey->addItem(zh(u8"波浪键（~ / `）"),0x35);
    for(const auto& key:macros::keys()){const int hid=macros::hidKey(key.id);if(hid>=4 && hid<=0xe7 && hid!=0x35)m_modeHotkey->addItem(QString::fromStdString(key.label),hid);}
    const QStringList mouseKeys={zh(u8"鼠标左键"),zh(u8"鼠标右键"),zh(u8"鼠标中键"),zh(u8"鼠标侧键 1"),zh(u8"鼠标侧键 2")};
    for(int i=0;i<5;i++)m_modeHotkey->addItem(mouseKeys[i],GP_INPUT_MOUSE_LEFT+i);
    status->contentLayout()->addWidget(FormKit::fieldRow(zh(u8"手柄 / 性能模式切换快捷键"),m_modeHotkey));
    m_modeHotkey->setToolTip(zh(u8"使用接在 Janus 上的原始键盘键或鼠标键。按一次切换，再按一次恢复；长按不重复。主程序保持运行即可，窗口不需要处于前台。按实际板子模式切换，保留其他参数、不写 Flash；USB 会重新识别。"));
    auto* modeHotkeyHint=new QLabel(zh(u8"按一次：手柄 ↔ 性能模式。长按只切换一次，切换时 USB 会重新识别。"));modeHotkeyHint->setWordWrap(true);status->contentLayout()->addWidget(modeHotkeyHint);
    connect(m_modeHotkey,&QComboBox::currentIndexChanged,this,[this]{m_role.setJanusModeHotkey(m_modeHotkey->currentData().toInt());m_modeHotkeyStates[m_role.secondary]=JanusModeHotkey{};});
    layout->addWidget(status);
    auto* settingsTabs=new QTabWidget;settingsTabs->setObjectName("janusSettingsGroups");layout->addWidget(settingsTabs);
    const auto tab=[&](const QString& title){auto* page=new QWidget;auto* row=new QVBoxLayout(page);row->setContentsMargins(0,10,0,0);settingsTabs->addTab(page,title);return row;};
    auto* runLayout=tab(zh(u8"运行与手柄"));auto* networkLayout=tab(zh(u8"盒子网络"));auto* bridgeLayout=tab(zh(u8"NET 转发"));
    auto* networkCard=new CardWidget(zh(u8"盒子自身的网络配置"),QStringLiteral("wifi"));
    auto* networkHint=new QLabel(zh(u8"这里修改 Janus 盒子自身的 IP、网关、子网掩码和 UDP 端口。硬件页填写的是连接目标。首次配置可先用串口连接盒子；新 IP 应与电脑网络匹配，并避免与其他设备重复。"));
    networkHint->setWordWrap(true);networkCard->contentLayout()->addWidget(networkHint);
    m_networkCurrent=new QLabel(zh(u8"尚未读取盒子网络配置。请先连接，再点击读取；下方字段是待应用值。"));
    m_networkCurrent->setWordWrap(true);m_networkCurrent->setTextFormat(Qt::PlainText);networkCard->contentLayout()->addWidget(m_networkCurrent);
    m_networkRead=new QPushButton(zh(u8"读取盒子网络配置"));networkCard->contentLayout()->addWidget(m_networkRead);
    m_networkFields=new QWidget;auto* networkFields=new QVBoxLayout(m_networkFields);networkFields->setContentsMargins(0,0,0,0);
    m_networkIp=new QLineEdit;m_networkIp->setPlaceholderText(zh(u8"先读取，或填写盒子要使用的新 IP"));
    m_networkGateway=new QLineEdit;m_networkGateway->setPlaceholderText(zh(u8"不使用网关可填 0.0.0.0"));
    m_networkMask=new QLineEdit;m_networkMask->setPlaceholderText(QStringLiteral("255.255.255.0"));
    m_networkPort=new QSpinBox;m_networkPort->setRange(1,65535);m_networkPort->setValue(17890);
    networkFields->addWidget(FormKit::fieldRow(zh(u8"盒子 IP（待应用）"),m_networkIp));
    networkFields->addWidget(FormKit::fieldRow(zh(u8"网关"),m_networkGateway));
    networkFields->addWidget(FormKit::fieldRow(zh(u8"子网掩码"),m_networkMask));
    networkFields->addWidget(FormKit::fieldRow(zh(u8"盒子 UDP 端口"),m_networkPort));
    networkCard->contentLayout()->addWidget(m_networkFields);
    auto* networkButtons=new QHBoxLayout;
    m_networkApply=new QPushButton(zh(u8"应用网络配置"));m_networkSave=new QPushButton(zh(u8"应用网络并保存板子配置"));
    networkButtons->addWidget(m_networkApply);networkButtons->addWidget(m_networkSave);networkCard->contentLayout()->addLayout(networkButtons);
    m_networkSave->setToolTip(zh(u8"先修改和读取核对网络，再保存板子当前全部运行配置；不会把本页尚未应用的键鼠参数一并下发。"));
    m_networkResult=new QLabel(zh(u8"网络修改会短暂断开网口控制；串口控制不受 IP 变化影响。只有应用并保存才写入 Flash，重启保存效果仍需核对。"));
    m_networkResult->setWordWrap(true);m_networkResult->setTextFormat(Qt::PlainText);networkCard->contentLayout()->addWidget(m_networkResult);
    m_networkUse=new QPushButton(zh(u8"填入硬件页并切换到网络连接"));networkCard->contentLayout()->addWidget(m_networkUse);
    connect(m_networkRead,&QPushButton::clicked,this,[this]{runNetworkOperation(0);});
    connect(m_networkApply,&QPushButton::clicked,this,[this]{runNetworkOperation(1);});
    connect(m_networkSave,&QPushButton::clicked,this,[this]{runNetworkOperation(2);});
    connect(m_networkUse,&QPushButton::clicked,this,[this]{
        if(m_networkValue){if(m_role.secondary)emit secondaryNetworkTargetRequested(janusIpv4Text(m_networkValue->ip),m_networkValue->port);
        else emit networkTargetRequested(janusIpv4Text(m_networkValue->ip),m_networkValue->port);}
    });
    networkLayout->addWidget(networkCard);networkLayout->addStretch();
    auto* bridgeCard=new CardWidget(zh(u8"KMBOX NET 协议映射"),QStringLiteral("wifi"));
    auto* bridgeHint=new QLabel(zh(u8"自动寻找并验证 Janus 串口及波特率，再把 KMBOX NET 网络指令转发到串口；不修改板子波特率。运行期间需要保持本程序开启。"));bridgeHint->setWordWrap(true);bridgeCard->contentLayout()->addWidget(bridgeHint);
    auto* bridgeAddress=new QComboBox;bridgeAddress->addItem(zh(u8"仅本机软件（127.0.0.1）"),QStringLiteral("127.0.0.1"));bridgeAddress->addItem(zh(u8"局域网软件（监听全部 IPv4 网卡）"),QStringLiteral("0.0.0.0"));
    auto* bridgePort=new QSpinBox;bridgePort->setRange(1,65535);bridgePort->setValue(12345);
    auto* bridgeUuid=new QLineEdit(QStringLiteral("1A2B3C4D"));bridgeUuid->setMaxLength(8);
    bridgeCard->contentLayout()->addWidget(FormKit::fieldRow(zh(u8"服务范围"),bridgeAddress));bridgeCard->contentLayout()->addWidget(FormKit::fieldRow(zh(u8"NET 端口"),bridgePort));bridgeCard->contentLayout()->addWidget(FormKit::fieldRow(zh(u8"NET UUID（8 位十六进制）"),bridgeUuid));
    auto* bridgeStatus=new QLabel(zh(u8"未启动。客户端填写本机 IP、上述端口和 UUID；无需选择串口或波特率。"));bridgeStatus->setWordWrap(true);bridgeStatus->setTextFormat(Qt::PlainText);bridgeCard->contentLayout()->addWidget(bridgeStatus);
    auto* bridgeSupport=new QLabel(zh(u8"支持鼠标、滚轮、键盘（6 个普通键＋修饰键）、按键监听和输入屏蔽。未实现 LCD、网络改参和轨迹自动化命令，会返回失败；监听不包含真实鼠标位移。长按保持至松开；停止服务、重新建立客户端会话时释放注入及本服务的屏蔽。"));bridgeSupport->setWordWrap(true);bridgeCard->contentLayout()->addWidget(bridgeSupport);
    auto* bridgeButton=new QPushButton(zh(u8"启动自动串口 → KMBOX NET"));bridgeButton->setCheckable(true);bridgeCard->contentLayout()->addWidget(bridgeButton);
    m_bridge=new JanusNetBridge(this);connect(m_bridge,&JanusNetBridge::statusChanged,bridgeStatus,&QLabel::setText);
    connect(bridgeButton,&QPushButton::toggled,this,[=,this](bool on){
        if(on && !m_bridge->start(bridgeAddress->currentData().toString(),static_cast<unsigned>(bridgePort->value()),bridgeUuid->text())){
            const QSignalBlocker blocker(bridgeButton);bridgeButton->setChecked(false);bridgeStatus->setText(zh(u8"地址、端口或 UUID 无效。UUID 需要 8 位十六进制。"));return;
        }
        if(!on)m_bridge->stop();bridgeAddress->setEnabled(!on);bridgePort->setEnabled(!on);bridgeUuid->setEnabled(!on);
        bridgeButton->setText(on?zh(u8"停止 NET 映射"):zh(u8"启动自动串口 → KMBOX NET"));
    });bridgeLayout->addWidget(bridgeCard);bridgeLayout->addStretch();
    auto* card = new CardWidget(zh(u8"待应用设置（改完后点击应用）"), QStringLiteral("adjustments"));
    m_fields = new QWidget; auto* fields = new QVBoxLayout(m_fields); fields->setContentsMargins(0,0,0,0); fields->setSpacing(10);
    m_mode = new QComboBox; m_mode->addItems({zh(u8"性能优先（性能模式）"), zh(u8"原设备优先（原透传模式）"),zh(u8"手柄模式（Windows XInput 兼容测试）")});
    fields->addWidget(FormKit::fieldRow(zh(u8"工作方式"),m_mode));
    m_modeHint=new QLabel;m_modeHint->setWordWrap(true);fields->addWidget(m_modeHint);
    m_gpFields=new QWidget;auto* gpEntry=new QVBoxLayout(m_gpFields);gpEntry->setContentsMargins(0,0,0,0);
    auto* openGamepad=new QPushButton(zh(u8"打开手柄映射与测试窗口"));gpEntry->addWidget(openGamepad);
    auto* gpSummary=new QLabel(zh(u8"在独立窗口设置品牌、灵敏度和键鼠映射，并测试按键、摇杆、扳机、震动与中心偏移。修改会保存到电脑，点击应用后才发送给板子。"));gpSummary->setWordWrap(true);gpEntry->addWidget(gpSummary);
    m_gpDialog=new QDialog(this);m_gpDialog->setWindowTitle(zh(u8"手柄映射与实时测试"));m_gpDialog->resize(1160,840);
    m_gpDialog->setMinimumSize(780,600);
    auto* dialogLayout=new QVBoxLayout(m_gpDialog);
    auto* tabs=new QTabWidget;dialogLayout->addWidget(tabs,1);
    auto* gpScroll=new QScrollArea;gpScroll->setWidgetResizable(true);gpScroll->setFrameShape(QFrame::NoFrame);
    auto* gpEditor=new QWidget;auto* gpLayout=new QVBoxLayout(gpEditor);gpLayout->setContentsMargins(16,16,16,16);gpScroll->setWidget(gpEditor);
    m_gpMapping=new GamepadMappingWidget;tabs->addTab(m_gpMapping,zh(u8"手柄映射"));
    tabs->addTab(gpScroll,zh(u8"型号与响应"));tabs->addTab(new GamepadTestWidget,zh(u8"实时测试"));
    connect(m_gpMapping,&GamepadMappingWidget::configurationChanged,this,&JanusControlPage::storeGamepad);
    connect(m_gpMapping,&GamepadMappingWidget::pauseAimWhenSwappedChanged,this,[this](bool on){m_role.setJanusPauseAimWhenSwapped(on);});
    m_gpResult=new QLabel(zh(u8"修改自动保存到电脑；应用到板子会切换到手柄模式，并重新识别 USB。"));m_gpResult->setWordWrap(true);m_gpResult->setTextFormat(Qt::PlainText);dialogLayout->addWidget(m_gpResult);
    auto* gpButtons=new QHBoxLayout;m_gpApply=new QPushButton(zh(u8"应用手柄映射"));m_gpSave=new QPushButton(zh(u8"应用并保存到板子"));auto* gpClose=new QPushButton(zh(u8"关闭"));
    gpButtons->addWidget(m_gpApply);gpButtons->addWidget(m_gpSave);gpButtons->addStretch();gpButtons->addWidget(gpClose);dialogLayout->addLayout(gpButtons);
    connect(openGamepad,&QPushButton::clicked,this,[this]{m_gpDialog->show();m_gpDialog->raise();m_gpDialog->activateWindow();});
    connect(gpClose,&QPushButton::clicked,m_gpDialog,&QDialog::close);
    const auto applyGamepad=[this](int operation){m_mode->setCurrentIndex(2);storeGamepad();runOperation(operation);};
    connect(m_gpApply,&QPushButton::clicked,this,[applyGamepad]{applyGamepad(1);});
    connect(m_gpSave,&QPushButton::clicked,this,[applyGamepad]{applyGamepad(2);});
    m_gpBrand=new QComboBox;m_gpModel=new QComboBox;m_gpCurve=new QComboBox;
    m_gpCurve->addItems({zh(u8"线性"),zh(u8"精细起步（二次曲线）")});
    QSet<QString> brands;for(uint16_t id=0;id<gp_profile_count();id++)if(gp_profile(id)->protocol==1)brands.insert(QString::fromUtf8(gp_profile(id)->brand));
    auto names=brands.values();names.sort();m_gpBrand->addItems(names);
    gpLayout->addWidget(FormKit::fieldRow(zh(u8"手柄品牌"),m_gpBrand));
    gpLayout->addWidget(FormKit::fieldRow(zh(u8"型号兼容模板"),m_gpModel));
    m_gpDetails=new QLabel;m_gpDetails->setWordWrap(true);m_gpDetails->setTextFormat(Qt::PlainText);gpLayout->addWidget(m_gpDetails);
    auto gpSpin=[&](const QString& label,int low,int high){auto* w=new QSpinBox;w->setRange(low,high);gpLayout->addWidget(FormKit::fieldRow(label,w));return w;};
    auto* responseTabs=new QTabWidget;responseTabs->setObjectName("gamepadResponseTabs");gpLayout->addWidget(responseTabs);
    auto* normalResponse=new QWidget;auto* normalLayout=new QVBoxLayout(normalResponse);
    auto* switchedResponse=new QWidget;auto* switchedLayout=new QVBoxLayout(switchedResponse);
    responseTabs->addTab(normalResponse,zh(u8"原布局鼠标响应"));responseTabs->addTab(switchedResponse,zh(u8"切换后鼠标响应"));
    const auto responseSpin=[&](QVBoxLayout* target,const char* name,const QString& label,int low,int high){auto* w=new QSpinBox;w->setObjectName(QString::fromLatin1(name));w->setRange(low,high);target->addWidget(FormKit::fieldRow(label,w));return w;};
    m_gpGain=responseSpin(normalLayout,"gpNormalGain",zh(u8"普通视角灵敏度"),1,409600);m_gpAds=responseSpin(normalLayout,"gpNormalAds",zh(u8"瞄准扳机按下时灵敏度"),1,409600);
    m_gpDeadzone=responseSpin(normalLayout,"gpNormalCompensation",zh(u8"摇杆起动补偿"),0,100);m_gpDeadzone->setSuffix(QStringLiteral(" %"));
    m_gpReturn=responseSpin(normalLayout,"gpNormalReturn",zh(u8"鼠标停止后的回中时间"),0,2000);m_gpReturn->setSuffix(QStringLiteral(" ms"));
    m_gpSmooth=responseSpin(normalLayout,"gpNormalSmoothing",zh(u8"鼠标摇杆平滑时间"),0,15);m_gpSmooth->setSuffix(QStringLiteral(" ms"));m_gpSmooth->setSpecialValueText(zh(u8"关闭"));
    normalLayout->addWidget(FormKit::fieldRow(zh(u8"鼠标响应曲线"),m_gpCurve));
    auto* normalHint=new QLabel(zh(u8"只用于原布局。水平、垂直反转在映射页的高级鼠标设置中调整。切换后使用右侧独立响应，切回时恢复本页参数。"));normalHint->setWordWrap(true);normalLayout->addWidget(normalHint);
    m_gpSwGain=responseSpin(switchedLayout,"gpSwitchedGain",zh(u8"普通视角灵敏度"),1,409600);m_gpSwAds=responseSpin(switchedLayout,"gpSwitchedAds",zh(u8"瞄准扳机按下时灵敏度"),1,409600);
    m_gpSwDeadzone=responseSpin(switchedLayout,"gpSwitchedCompensation",zh(u8"摇杆起动补偿"),0,100);m_gpSwDeadzone->setSuffix(QStringLiteral(" %"));
    m_gpSwReturn=responseSpin(switchedLayout,"gpSwitchedReturn",zh(u8"鼠标停止后的回中时间"),0,2000);m_gpSwReturn->setSuffix(QStringLiteral(" ms"));
    m_gpSwSmooth=responseSpin(switchedLayout,"gpSwitchedSmoothing",zh(u8"鼠标摇杆平滑时间"),0,15);m_gpSwSmooth->setSuffix(QStringLiteral(" ms"));m_gpSwSmooth->setSpecialValueText(zh(u8"关闭"));
    m_gpSwCurve=new QComboBox;m_gpSwCurve->setObjectName("gpSwitchedCurve");m_gpSwCurve->addItems({zh(u8"线性"),zh(u8"精细起步（二次曲线）")});switchedLayout->addWidget(FormKit::fieldRow(zh(u8"鼠标响应曲线"),m_gpSwCurve));
    m_gpSwInvertX=new QCheckBox(zh(u8"反转水平"));m_gpSwInvertY=new QCheckBox(zh(u8"反转垂直"));m_gpSwInvertX->setObjectName("gpSwitchedInvertX");m_gpSwInvertY->setObjectName("gpSwitchedInvertY");switchedLayout->addWidget(m_gpSwInvertX);switchedLayout->addWidget(m_gpSwInvertY);
    auto* switchedHint=new QLabel(zh(u8"仅用于交换布局后的鼠标摇杆，与原布局分别保存。两套数值不同时需要 Janus API 10 或更新固件；应用时会检查支持情况。"));switchedHint->setWordWrap(true);switchedLayout->addWidget(switchedHint);
    m_gpSmooth->setToolTip(zh(u8"按时间平均鼠标位移，避免鼠标报告之间反复归零。默认 8 ms，可平稳衔接 125/250/500/1000 Hz 的连续移动；数值越大越平滑，也会增加响应延迟。0 关闭。只影响鼠标映射，键盘摇杆保持即时。"));
    m_gpLeftLimit=gpSpin(zh(u8"左摇杆最大幅度（0 不限）"),0,100);m_gpRightLimit=gpSpin(zh(u8"右摇杆最大幅度（0 不限）"),0,100);
    for(auto* limit:{m_gpLeftLimit,m_gpRightLimit}){limit->setSuffix(QStringLiteral(" %"));limit->setSpecialValueText(zh(u8"0 · 不限制"));limit->setToolTip(zh(u8"限制这根摇杆实际输出的最大偏转，所有方向使用同一个圆形边界。0 表示不额外限幅，实际最大仍为手柄满幅 100%。限制跟随左/右摇杆位置，不随布局交换。"));}
    m_gpRandom=new QPushButton(zh(u8"左摇杆最大随机：关"));m_gpRandom->setCheckable(true);gpLayout->addWidget(m_gpRandom);
    m_gpRandom->setToolTip(zh(u8"仅作用于左摇杆：每次从中心重新推动时，在下方范围抽取一个最大幅度；本次推动保持不变，回到中心后才重新抽取。左摇杆固定上限同时生效，取较小值。交换布局后仍只作用于左摇杆。"));
    m_gpRandomRange=new QWidget;auto* randomLayout=new QHBoxLayout(m_gpRandomRange);randomLayout->setContentsMargins(0,0,0,0);
    m_gpRandomMin=new QSpinBox;m_gpRandomMax=new QSpinBox;for(auto* bound:{m_gpRandomMin,m_gpRandomMax}){bound->setRange(1,100);bound->setSuffix(QStringLiteral(" %"));}
    randomLayout->addWidget(new QLabel(zh(u8"左摇杆随机上限范围")));randomLayout->addWidget(m_gpRandomMin);randomLayout->addWidget(new QLabel(zh(u8"至")));randomLayout->addWidget(m_gpRandomMax);gpLayout->addWidget(m_gpRandomRange);
    m_gpGain->setToolTip(zh(u8"鼠标位移转换为摇杆偏转的倍率。数值越大，同样的鼠标移动产生的摇杆偏转越大；仍会受到游戏灵敏度与最大转向速度限制。"));
    m_gpAds->setToolTip(zh(u8"输出的 LT 扳机被触发时使用的鼠标倍率，用于瞄准状态。快捷切换后，以实际输出到 LT 的输入为准。"));
    m_gpDeadzone->setToolTip(zh(u8"原布局鼠标摇杆的初始偏转，用来越过游戏死区。交换布局后使用另一套独立补偿；键盘映射不添加此补偿。过高会使小幅移动变突兀。"));
    m_gpReturn->setToolTip(zh(u8"鼠标平滑窗口结束后，模拟摇杆额外回到中心的时间，最大 2000 ms。0 ms 不额外拖尾；过短可能出现断续感，过长则会在停止鼠标后继续转向。应根据实际鼠标和游戏调整。"));
    m_gpCurve->setToolTip(zh(u8"线性曲线直接按鼠标位移响应；二次曲线减小小幅输入的偏转，便于细调，大幅输入仍可达到满幅。"));
    gpLayout->addStretch();
    fields->addWidget(m_gpFields);
    connect(m_gpBrand,&QComboBox::currentTextChanged,this,[this]{populateGamepadModels();storeGamepad();});
    connect(m_gpModel,&QComboBox::currentIndexChanged,this,[this]{storeGamepad();updateGamepadDetails();});
    connect(m_gpCurve,&QComboBox::currentIndexChanged,this,[this]{storeGamepad();});
    connect(m_gpSwCurve,&QComboBox::currentIndexChanged,this,[this]{storeGamepad();});
    for(auto* flag:{m_gpSwInvertX,m_gpSwInvertY})connect(flag,&QCheckBox::toggled,this,[this]{storeGamepad();});
    for(auto* spin:{m_gpGain,m_gpAds,m_gpDeadzone,m_gpReturn,m_gpSmooth,m_gpLeftLimit,m_gpRightLimit,m_gpSwGain,m_gpSwAds,m_gpSwDeadzone,m_gpSwReturn,m_gpSwSmooth})connect(spin,&QSpinBox::valueChanged,this,[this]{storeGamepad();});
    connect(m_gpRandom,&QPushButton::toggled,this,[this](bool on){m_gpRandom->setText(on?zh(u8"左摇杆最大随机：开"):zh(u8"左摇杆最大随机：关"));m_gpRandomRange->setEnabled(on);storeGamepad();});
    connect(m_gpRandomMin,&QSpinBox::valueChanged,this,[this](int value){if(value>m_gpRandomMax->value()){const QSignalBlocker block(m_gpRandomMax);m_gpRandomMax->setValue(value);}storeGamepad();});
    connect(m_gpRandomMax,&QSpinBox::valueChanged,this,[this](int value){if(value<m_gpRandomMin->value()){const QSignalBlocker block(m_gpRandomMin);m_gpRandomMin->setValue(value);}storeGamepad();});
    m_manualMouse=new QCheckBox(zh(u8"允许手动操作鼠标"));
    m_manualKeyboard=new QCheckBox(zh(u8"允许手动操作键盘"));
    fields->addWidget(m_manualMouse);fields->addWidget(m_manualKeyboard);
    auto* manualHint=new QLabel(zh(u8"这两个开关决定：你亲手操作接在 Janus 上的鼠标、键盘，是否传给被控电脑。关闭只停止相应的手动输入转发，软件注入仍可工作；实际可用性还受设备接口和屏蔽设置影响。"));
    manualHint->setWordWrap(true);fields->addWidget(manualHint);
    m_rate = new QComboBox; m_rate->addItems({QStringLiteral("1K"),QStringLiteral("2K"),QStringLiteral("4K"),QStringLiteral("8K")});
    fields->addWidget(FormKit::fieldRow(zh(u8"性能模式上报档位"),m_rate));
    m_clone = new QCheckBox(zh(u8"克隆已连接设备的身份")); fields->addWidget(m_clone);
    m_clone->setToolTip(zh(u8"克隆失败时可能回退默认身份。请读取板子实际 VID/PID，并与原设备核对。厂商私有功能未全面验证。"));
    auto* more=new QPushButton(zh(u8"更多设置：细分、保护、连接后自动应用"));more->setCheckable(true);fields->addWidget(more);
    auto* advanced=new QWidget;auto* advancedLayout=new QVBoxLayout(advanced);advancedLayout->setContentsMargins(0,0,0,0);
    advanced->setVisible(false);fields->addWidget(advanced);
    connect(more,&QPushButton::toggled,advanced,&QWidget::setVisible);
    m_smooth = new QCheckBox(zh(u8"轨迹细分（会增加延迟）")); advancedLayout->addWidget(m_smooth);
    auto spin = [&](const QString& name, int low, int high) {
        auto* box=new QSpinBox; box->setRange(low,high); advancedLayout->addWidget(FormKit::fieldRow(name,box)); return box;
    };
    m_steps=spin(zh(u8"细分数"),1,16); m_maxstep=spin(zh(u8"每步最大位移"),1,255);
    m_timeout=spin(zh(u8"断连保护（0 为关闭）"),0,10000); m_timeout->setSuffix(QStringLiteral(" ms"));
    m_kbdHold=spin(zh(u8"注入键盘卡键保护（0 为关闭）"),0,60000); m_kbdHold->setSuffix(QStringLiteral(" ms"));
    m_autoApply=new QCheckBox(zh(u8"连接后自动应用本页设置（可选）")); advancedLayout->addWidget(m_autoApply);
    m_connectionBehavior=new QLabel;m_connectionBehavior->setWordWrap(true);fields->addWidget(m_connectionBehavior);
    card->contentLayout()->addWidget(m_fields);
    m_result=new QLabel(zh(u8"本页显示待应用设置，不代表板子已经生效。「应用」改变本次运行；「保存」还会写入板子，供下次上电使用。"));
    m_result->setWordWrap(true); m_result->setTextFormat(Qt::PlainText); card->contentLayout()->addWidget(m_result);
    auto* buttons=new QHBoxLayout;
    m_apply=new QPushButton(zh(u8"应用到板子")); m_save=new QPushButton(zh(u8"应用并保存到板子"));
    m_save->setToolTip(zh(u8"先应用本组键鼠设置，再保存板子当前全部配置，包含此前已经生效的网络参数。"));
    m_panic=new QPushButton(zh(u8"清空当前注入并松开按键"));
    m_panic->setToolTip(zh(u8"清空正在注入的移动，释放注入按键。保留真实键鼠输入。"));
    for(auto* button:{m_apply,m_save,m_panic}) buttons->addWidget(button);
    card->contentLayout()->addLayout(buttons); runLayout->addWidget(card); layout->addStretch();
    connect(m_target,&QComboBox::currentIndexChanged,this,[this]{
        m_role.secondary=m_target->currentData().toBool();m_networkValue.reset();
        m_boardState->setText(zh(u8"已切换盒子，请刷新当前板子状态。"));
        m_networkCurrent->setText(zh(u8"请读取当前盒子的网络配置。"));
        m_gpDialog->setWindowTitle(m_target->currentText()+zh(u8" · 手柄映射与测试"));loadFields();refreshStatus();
    });
    loadFields();
    auto& cm=m_role;
    connect(&ConfigManager::instance(),&ConfigManager::configLoaded,this,&JanusControlPage::loadFields);
    connect(m_mode,&QComboBox::currentIndexChanged,this,[this](int v){m_role.setJanusMode(v);updateExplanations();});
    const auto manualChanged=[this]{m_role.setJanusPassMode(
        mouse_driver::janusManualInputMode(m_manualMouse->isChecked(),m_manualKeyboard->isChecked()));};
    connect(m_manualMouse,&QCheckBox::toggled,this,manualChanged);
    connect(m_manualKeyboard,&QCheckBox::toggled,this,manualChanged);
    connect(m_rate,&QComboBox::currentIndexChanged,this,[this](int v){m_role.setJanusRate(v);});
    connect(m_clone,&QCheckBox::toggled,this,[this](bool v){m_role.setJanusIdentityClone(v);updateExplanations();});
    connect(m_smooth,&QCheckBox::toggled,this,[this](bool v){m_role.setJanusSmooth(v);m_steps->setEnabled(v);m_maxstep->setEnabled(v);});
    connect(m_steps,&QSpinBox::valueChanged,this,[this](int v){m_role.setJanusSmoothSteps(v);});
    connect(m_maxstep,&QSpinBox::valueChanged,this,[this](int v){m_role.setJanusSmoothMaxstep(v);});
    connect(m_timeout,&QSpinBox::valueChanged,this,[this](int v){m_role.setJanusInjectTimeoutMs(v);});
    connect(m_kbdHold,&QSpinBox::valueChanged,this,[this](int v){m_role.setJanusKbdHoldMs(v);});
    connect(m_autoApply,&QCheckBox::toggled,this,[this](bool v){m_role.setJanusApplyOnConnect(v);updateExplanations();});
    connect(m_read,&QPushButton::clicked,this,[this]{runOperation(0);});
    connect(m_apply,&QPushButton::clicked,this,[this]{runOperation(1);});
    connect(m_save,&QPushButton::clicked,this,[this]{runOperation(2);});
    connect(m_panic,&QPushButton::clicked,this,[this]{runOperation(3);});
    auto& actions=HardwareActions::instance();
    connect(&actions,&HardwareActions::started,this,[this](const QString& name){
        if(name.startsWith(QStringLiteral("Janus"))&&m_pendingSecondary!=m_role.secondary)return;
        if(name.startsWith(zh(u8"Janus 网络"))) {
            m_networkResult->setStyleSheet({});m_networkResult->setText(name+zh(u8"：正在处理…"));return;
        }
        if(name.startsWith(QStringLiteral("Janus"))) {
            m_result->setStyleSheet({});m_result->setText(name+zh(u8"：正在处理…"));
            m_gpResult->setStyleSheet({});m_gpResult->setText(name+zh(u8"：正在处理…"));
            if(name.contains(zh(u8"应用")))m_boardState->setText(zh(u8"正在修改板子设置，完成后读取核对。"));
        }
        else {m_result->setStyleSheet({});m_result->setText(zh(u8"正在连接；收到板子有效回复后再读取实际状态。"));
            m_boardState->setText(zh(u8"连接已变更，之前读取的板子状态已作废。"));
            m_networkValue.reset();m_networkCurrent->setText(zh(u8"连接已变更，请重新读取盒子网络配置。"));}
    });
    connect(&actions,&HardwareActions::busyChanged,this,[this](bool){refreshStatus();});
    connect(&actions,&HardwareActions::finished,this,[this](const QString& name,bool ok,const QString& message){
        if(name.startsWith(QStringLiteral("Janus"))&&m_pendingSecondary!=m_role.secondary){refreshStatus();return;}
        if(name.startsWith(zh(u8"Janus 网络"))) {
            const auto& result=HardwareActions::instance().lastResult();
            m_networkResult->setStyleSheet(ok ? QStringLiteral("color:#2e7d32;") : QStringLiteral("color:#c62828;"));
            m_networkResult->setText(message);m_networkValue=result.network;
            if(m_networkValue) {
                const auto& net=*m_networkValue;
                m_networkIp->setText(janusIpv4Text(net.ip));m_networkGateway->setText(janusIpv4Text(net.gateway));
                m_networkMask->setText(janusIpv4Text(net.mask));m_networkPort->setValue(net.port);
                m_networkCurrent->setText(zh(u8"已读取盒子配置：IP %1:%2，网关 %3，掩码 %4。\n网络栈%5；网线链路%6。")
                    .arg(janusIpv4Text(net.ip)).arg(net.port).arg(janusIpv4Text(net.gateway)).arg(janusIpv4Text(net.mask))
                    .arg((net.flags&1)?zh(u8"就绪"):zh(u8"未就绪"))
                    .arg(!(net.flags&1)?zh(u8"未知（网络栈未就绪）"):(net.flags&2)?zh(u8"已连接"):zh(u8"未检测到链路")));
            } else m_networkCurrent->setText(zh(u8"本次未能确认盒子当前网络配置，请按下方提示检查。"));
            if(result.reconnectRequired)m_boardState->setText(zh(u8"网络配置已修改或结果待确认，需要重新连接后刷新板子状态。"));
            refreshStatus();return;
        }
        if(name.startsWith(QStringLiteral("Janus"))) {
            m_result->setStyleSheet(ok ? QStringLiteral("color:#2e7d32;") : QStringLiteral("color:#c62828;"));
            m_result->setText(name+QStringLiteral("：")+message);
            m_gpResult->setStyleSheet(m_result->styleSheet());m_gpResult->setText(m_result->text());
            const auto& state=HardwareActions::instance().lastResult().boardState;
            if(const auto mode=HardwareActions::instance().lastResult().boardMode)m_mode->setCurrentIndex(static_cast<int>(*mode));
            if(!state.isEmpty())m_boardState->setText(zh(u8"读取时间（北京时间）：")+
                QDateTime::currentDateTimeUtc().toTimeZone(QTimeZone("Asia/Shanghai")).toString(QStringLiteral("HH:mm:ss"))+QStringLiteral("\n")+state);
            else if(!ok)m_boardState->setText(zh(u8"本次未能确认板子当前状态，请检查连接后刷新；此前显示的状态已作废。"));
        }
        refreshStatus();
        if(name==zh(u8"连接硬件") && ok)QTimer::singleShot(0,this,[this]{
            if(!HardwareActions::instance().busy() && m_read->isEnabled())runOperation(0);
        });
    });
    auto* timer=new QTimer(this); timer->setInterval(1000);
    connect(timer,&QTimer::timeout,this,&JanusControlPage::refreshStatus);timer->start();refreshStatus();
    auto* hotkeyTimer=new QTimer(this);hotkeyTimer->setInterval(16);hotkeyTimer->setTimerType(Qt::PreciseTimer);
    connect(hotkeyTimer,&QTimer::timeout,this,&JanusControlPage::pollModeHotkey);hotkeyTimer->start();
}

void JanusControlPage::loadFields() {
    auto& cm=m_role;
    const QSignalBlocker a(m_mode),b(m_manualMouse),bk(m_manualKeyboard),c(m_rate),d(m_clone),e(m_smooth),f(m_steps),
                         g(m_maxstep),h(m_timeout),i(m_kbdHold),j(m_autoApply),k(m_modeHotkey);
    m_modeHotkey->setCurrentIndex(qMax(0,m_modeHotkey->findData(cm.janusModeHotkey())));m_modeHotkeyStates[m_role.secondary]=JanusModeHotkey{};
    loadGamepad();
    m_mode->setCurrentIndex(cm.janusMode());m_rate->setCurrentIndex(cm.janusRate());
    m_manualMouse->setChecked(mouse_driver::janusAllowsManualMouse(cm.janusPassMode()));
    m_manualKeyboard->setChecked(mouse_driver::janusAllowsManualKeyboard(cm.janusPassMode()));
    m_clone->setChecked(cm.janusIdentityClone());m_smooth->setChecked(cm.janusSmooth());
    m_steps->setValue(cm.janusSmoothSteps());m_maxstep->setValue(cm.janusSmoothMaxstep());
    m_steps->setEnabled(cm.janusSmooth());m_maxstep->setEnabled(cm.janusSmooth());
    m_timeout->setValue(cm.janusInjectTimeoutMs());m_kbdHold->setValue(cm.janusKbdHoldMs());m_autoApply->setChecked(cm.janusApplyOnConnect());
    updateExplanations();
}

void JanusControlPage::updateExplanations() {
    const bool gamepad=m_mode->currentIndex()==2;
    m_gpFields->setVisible(gamepad);m_clone->setEnabled(!gamepad);
    const bool original=m_mode->currentIndex()==1;
    m_rate->setEnabled(!original && !gamepad);
    m_modeHint->setText(gamepad ? zh(u8"手柄模式：可用键鼠映射或直接连接标准 USB HID 手柄；输入来源在映射窗口选择。真实手柄和多个布局切换按键需要 API 11 固件。切换会重新识别 USB 设备。") : original ?
        zh(u8"原设备优先：尽量保留原鼠标／接收器的样子和上报节奏；软件仍能注入。上报速度跟随原设备，性能档位在这里不生效。原设备接口不一定能容纳另插的键盘。")+
          (m_clone->isChecked() ? QString() : zh(u8"当前没有勾选设备克隆，因此仍会使用 Janus 自带身份。")) :
        zh(u8"性能优先：优先处理软件注入，可合并真实键鼠输入；可克隆设备身份，但会调整接口和上报节奏。选择 8K 不代表完整动作延迟一定达到 0.125ms。"));
    m_connectionBehavior->setText(m_autoApply->isChecked() ?
        zh(u8"连接后行为：自动应用已开启，重连成功后会下发本页设置，可能让被控电脑重新识别设备。可在更多设置中关闭。") :
        zh(u8"连接后行为：只验证连接并读取板子状态；点击应用才下发本页设置。"));
}

void JanusControlPage::refreshStatus() {
    const bool busy=HardwareActions::instance().busy();
    std::unique_lock<std::mutex> lock(inputDeviceMutex,std::try_to_lock);
    const auto driver=lock.owns_lock()?roleDriver(m_role.secondary):nullptr;
    const bool connected=driver && driver->isOpen();
    QString state=zh(u8"未连接 Janus，请到硬件页连接。");
    if(connected) {
        const auto diag=driver->connection()->diag();
        state=(diag.linkUp ? zh(u8"已连接 Janus：") : zh(u8"尚未确认板子回复："))+
              QString::fromUtf8(driver->connection()->endpointName());
        if(driver->boardFaultCode()) state+=zh(u8"；板子故障码 0x")+QString::number(driver->boardFaultCode(),16);
        if(!roleError(m_role.secondary).empty())state+=QStringLiteral("\n")+QString::fromStdString(roleError(m_role.secondary));
    } else if(!lock.owns_lock()) state=zh(u8"正在更新连接状态…");
    m_connection->setText(state);
    m_connection->setStyleSheet(connected ? QStringLiteral("color:#2e7d32;") : QStringLiteral("color:#c62828;"));
    m_target->setEnabled(!busy);
    m_fields->setEnabled(!busy);
    for(auto* button:{m_read,m_apply,m_save,m_panic})button->setEnabled(!busy && connected);
    m_gpApply->setEnabled(!busy && connected);m_gpSave->setEnabled(!busy && connected);
    m_modeHotkey->setEnabled(!busy);
    m_networkFields->setEnabled(!busy);m_networkRead->setEnabled(!busy && connected);
    m_networkApply->setEnabled(!busy && connected && m_networkValue.has_value());
    m_networkSave->setEnabled(m_networkApply->isEnabled());
    m_networkUse->setEnabled(!busy && m_networkValue && janus::validNetworkConfig(*m_networkValue) && (m_networkValue->flags&1));
}

void JanusControlPage::pollModeHotkey(){
    if(HardwareActions::instance().busy())return;
    for(unsigned role=0;role<2;role++){
        const auto cfg=runtime_config::read();
        const bool enabled=role?(cfg->secondary_box.enabled&&cfg->secondary_box.method=="JANUS"):cfg->input_method=="JANUS";
        const int source=enabled?(role?cfg->secondary_box.janus_mode_hotkey:cfg->janus_mode_hotkey):0;
        if(!source){m_modeHotkeyStates[role]=JanusModeHotkey{};continue;}
        int state=-1;
        {std::unique_lock lock(inputDeviceMutex,std::try_to_lock);if(!lock.owns_lock())return;
         auto driver=roleDriver(role);if(driver&&driver->isOpen())state=source>=GP_INPUT_MOUSE_LEFT?
             driver->physicalButtonPressed(source-GP_INPUT_MOUSE_LEFT+1):driver->physicalKeyPressed(source);}
        if(m_modeHotkeyStates[role].sample(source,state,!QApplication::activePopupWidget())){runOperation(4,role!=0);break;}
    }
}

void JanusControlPage::runNetworkOperation(int operation) {
    janus::NetworkConfig desired;QString error;
    if(operation && !parseJanusNetworkFields(m_networkIp->text(),m_networkGateway->text(),m_networkMask->text(),m_networkPort->value(),desired,error)) {
        m_networkResult->setStyleSheet(QStringLiteral("color:#c62828;"));m_networkResult->setText(error);return;
    }
    const QString name=QStringList{zh(u8"Janus 网络读取"),zh(u8"Janus 网络应用"),zh(u8"Janus 网络应用并保存")}.value(operation);
    m_pendingSecondary=m_role.secondary;
    HardwareActions::instance().run(name,[operation,desired,secondary=m_role.secondary]{
        std::lock_guard<std::mutex> operationLock(mouse_driver::deviceOperationMutex());
        std::shared_ptr<mouse_driver::JanusDriver> driver;
        {std::lock_guard<std::mutex> lock(inputDeviceMutex);driver=roleDriver(secondary);}
        if(!driver)return Result{false,zh(u8"Janus 未连接，请先到硬件页连接。")};
        auto result=performJanusNetworkOperation(*driver,desired,operation);
        if(result.reconnectRequired){
            std::lock_guard<std::mutex> lock(inputDeviceMutex);
            if(roleDriver(secondary)==driver)roleError(secondary)="网络配置已修改或结果待确认，请按控制页提示用新地址重新连接，或使用串口读取。";
        }
        return result;
    });
}

void JanusControlPage::runOperation(int operation,std::optional<bool> role) {
    auto cm=m_role;if(role)cm.secondary=*role;
    if((operation==4 && cm.secondary==m_role.secondary) || (cm.janusMode()==2 && (operation==1 || operation==2)))storeGamepad();
    m_pendingSecondary=cm.secondary;
    mouse_driver::JanusBoardSettings settings;
    settings.mode=cm.janusMode();settings.pass_mode=cm.janusPassMode();settings.rate=cm.janusRate();
    const bool applyingGamepad=settings.mode==2 && (operation==1 || operation==2);
    const bool validGamepad=janus::gamepadFromHex(cm.janusGamepadConfig().toStdString(),settings.gamepad);
    if(applyingGamepad && (!validGamepad || m_gpModel->currentIndex()<0 ||
        gp_model_id(settings.gamepad.data())!=m_gpModel->currentData().toUInt())){
        m_result->setText(zh(u8"当前品牌/型号没有可用模板或配置无效，请重新选择兼容模板。"));
        m_gpResult->setStyleSheet(QStringLiteral("color:#c62828;"));m_gpResult->setText(m_result->text());return;
    }
    settings.smooth=cm.janusSmooth();settings.smooth_steps=cm.janusSmoothSteps();settings.smooth_maxstep=cm.janusSmoothMaxstep();
    settings.inject_timeout=cm.janusInjectTimeoutMs();settings.kbd_hold=cm.janusKbdHoldMs();settings.identity_clone=cm.janusIdentityClone();
    const QString label=QStringList{zh(u8"Janus 读取状态"),zh(u8"Janus 应用参数"),zh(u8"Janus 应用并保存"),zh(u8"Janus 释放注入"),zh(u8"Janus 快速切换模式")}.value(operation);
    HardwareActions::instance().run(label,[operation,settings,secondary=cm.secondary] {
        std::lock_guard<std::mutex> operationLock(mouse_driver::deviceOperationMutex());
        std::shared_ptr<mouse_driver::JanusDriver> driver;
        {std::lock_guard<std::mutex> lock(inputDeviceMutex);driver=roleDriver(secondary);}
        if(!driver || !driver->isOpen())return Result{false,zh(u8"Janus 未连接，请到硬件页选择串口或网络并连接。")};
        auto result=performJanusOperation(*driver,settings,operation);
        if(result.ok && (operation==1 || operation==2)) {
            std::lock_guard<std::mutex> lock(inputDeviceMutex);
            if(roleDriver(secondary)==driver)roleError(secondary).clear();
        }
        return result;
    });
}

void JanusControlPage::loadGamepad(){
    const QSignalBlocker brandBlock(m_gpBrand);
    if(!janus::gamepadFromHex(m_role.janusGamepadConfig().toStdString(),m_gpConfig))m_gpConfig=janus::defaultGamepad();
    const auto* p=gp_profile(gp_model_id(m_gpConfig.data()));m_gpBrand->setCurrentText(QString::fromUtf8(p->brand));populateGamepadModels();
    const QSignalBlocker a(m_gpGain),b(m_gpAds),c(m_gpDeadzone),d(m_gpReturn),e(m_gpCurve),f(m_gpSmooth),g(m_gpLeftLimit),h(m_gpRightLimit),i(m_gpRandom),j(m_gpRandomMin),k(m_gpRandomMax);
    m_gpGain->setValue(gp_parameter(m_gpConfig.data(),GP_GAIN_LO));m_gpAds->setValue(gp_parameter(m_gpConfig.data(),GP_ADS_LO));
    m_gpDeadzone->setValue(gp_parameter(m_gpConfig.data(),GP_DEADZONE));m_gpReturn->setValue(gp_parameter(m_gpConfig.data(),GP_RETURN_MS));m_gpCurve->setCurrentIndex(m_gpConfig[GP_CURVE]);
    const QSignalBlocker sa(m_gpSwGain),sb(m_gpSwAds),sc(m_gpSwDeadzone),sd(m_gpSwReturn),se(m_gpSwSmooth),sf(m_gpSwCurve),sg(m_gpSwInvertX),sh(m_gpSwInvertY);
    uint8_t response[GP_RESPONSE_BYTES];gp_response_get(m_gpConfig.data(),1,response);
    m_gpSwGain->setValue(gp_response_parameter(response,GPR_GAIN));m_gpSwAds->setValue(gp_response_parameter(response,GPR_ADS));m_gpSwDeadzone->setValue(response[GPR_DEADZONE]);
    m_gpSwReturn->setValue(gp_response_parameter(response,GPR_RETURN));m_gpSwSmooth->setValue(response[GPR_SMOOTH]);m_gpSwCurve->setCurrentIndex(response[GPR_CURVE]);m_gpSwInvertX->setChecked(response[GPR_FLAGS]&2);m_gpSwInvertY->setChecked(response[GPR_FLAGS]&1);
    m_gpSmooth->setValue(m_gpConfig[GP_MOUSE_SMOOTH]);m_gpLeftLimit->setValue(m_gpConfig[GP_LEFT_LIMIT]);m_gpRightLimit->setValue(m_gpConfig[GP_RIGHT_LIMIT]);
    m_gpRandom->setChecked(m_gpConfig[GP_RANDOM_ENABLED]);m_gpRandomMin->setValue(m_gpConfig[GP_RANDOM_MIN]);m_gpRandomMax->setValue(m_gpConfig[GP_RANDOM_MAX]);
    m_gpRandomRange->setEnabled(m_gpRandom->isChecked());m_gpRandom->setText(m_gpRandom->isChecked()?zh(u8"左摇杆最大随机：开"):zh(u8"左摇杆最大随机：关"));
    gp_upgrade(m_gpConfig.data());m_gpMapping->setConfiguration(m_gpConfig);
    m_gpMapping->setPauseAimWhenSwapped(m_role.janusPauseAimWhenSwapped());
    updateGamepadDetails();
}
void JanusControlPage::populateGamepadModels(){
    const QSignalBlocker block(m_gpModel);m_gpModel->clear();int selected=-1;
    for(uint16_t id=0;id<gp_profile_count();id++){
        const auto* p=gp_profile(id);if(p->protocol!=1 || QString::fromUtf8(p->brand)!=m_gpBrand->currentText())continue;
        m_gpModel->addItem(QString::fromUtf8(p->model)+QStringLiteral(" · XInput"),id);
        if(id==gp_model_id(m_gpConfig.data()))selected=m_gpModel->count()-1;
    }
    if(selected<0)for(int i=0;i<m_gpModel->count();i++)if(gp_profile(static_cast<uint16_t>(m_gpModel->itemData(i).toUInt()))->protocol==1){selected=i;break;}
    m_gpModel->setCurrentIndex(selected);updateGamepadDetails();
}
void JanusControlPage::storeGamepad(){
    if(m_gpModel->currentIndex()<0)return;
    auto c=m_gpMapping->configuration();auto model=static_cast<uint16_t>(m_gpModel->currentData().toUInt());c[1]=static_cast<uint8_t>(model);c[2]=static_cast<uint8_t>(model>>8);
    c[GP_CURVE]=static_cast<uint8_t>(m_gpCurve->currentIndex());gp_set_parameter(c.data(),GP_DEADZONE,m_gpDeadzone->value());gp_set_parameter(c.data(),GP_RETURN_MS,m_gpReturn->value());
    gp_set_parameter(c.data(),GP_GAIN_LO,m_gpGain->value());gp_set_parameter(c.data(),GP_ADS_LO,m_gpAds->value());
    c[GP_MOUSE_SMOOTH]=static_cast<uint8_t>(m_gpSmooth->value());c[GP_LEFT_LIMIT]=static_cast<uint8_t>(m_gpLeftLimit->value());c[GP_RIGHT_LIMIT]=static_cast<uint8_t>(m_gpRightLimit->value());
    c[GP_RANDOM_ENABLED]=m_gpRandom->isChecked()?1:0;c[GP_RANDOM_MIN]=static_cast<uint8_t>(m_gpRandomMin->value());c[GP_RANDOM_MAX]=static_cast<uint8_t>(m_gpRandomMax->value());
    uint8_t response[GP_RESPONSE_BYTES]={0};
    gp_response_set_parameter(response,GPR_GAIN,m_gpSwGain->value());gp_response_set_parameter(response,GPR_ADS,m_gpSwAds->value());gp_response_set_parameter(response,GPR_RETURN,m_gpSwReturn->value());
    response[GPR_DEADZONE]=static_cast<uint8_t>(m_gpSwDeadzone->value());response[GPR_SMOOTH]=static_cast<uint8_t>(m_gpSwSmooth->value());response[GPR_CURVE]=static_cast<uint8_t>(m_gpSwCurve->currentIndex());response[GPR_FLAGS]=(m_gpSwInvertX->isChecked()?2:0)|(m_gpSwInvertY->isChecked()?1:0);
    if(!gp_response_set(c.data(),1,response))return;
    if(gp_valid(c.data(),static_cast<uint16_t>(c.size()))){m_gpConfig=c;m_role.setJanusGamepadConfig(QString::fromStdString(janus::gamepadHex(c)));}
}
void JanusControlPage::updateGamepadDetails(){
    if(m_gpModel->currentIndex()<0){m_gpDetails->setText(zh(u8"此品牌的协议尚未实现，暂不能应用。"));return;}
    auto* p=gp_profile(static_cast<uint16_t>(m_gpModel->currentData().toUInt()));if(!p)return;
    m_gpDetails->setText(zh(u8"XInput USB 手柄 · VID:PID %1:%2\n仅列出已实现的 XInput 兼容模板。默认左摇杆 WASD、右摇杆鼠标；第二输入与扩大后的响应范围需要 API 9 固件。")
        .arg(p->vid,4,16,QLatin1Char('0')).arg(p->pid,4,16,QLatin1Char('0')));
}
