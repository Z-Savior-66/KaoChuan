#include "SecondaryBoxWidget.h"
#include "../../src/config/config.h"
#include "mouse/mouse_driver.h"
#include <mutex>
extern Config config;
extern std::recursive_mutex configMutex;
extern std::mutex inputDeviceMutex;
extern std::shared_ptr<mouse_driver::IDriver> secondaryInputDriver;
extern std::string secondaryInputLastError;
void reconnectKeyboardDevice();
#include "config/ConfigManager.h"
#include "config/config_bridge.h"
#include "runtime/config_snapshot.h"
#include "mouse/janus_driver.h"
#include "hardware/HardwareActions.h"
#include "widgets/CardWidget.h"
#include "widgets/FormKit.h"
#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QSpinBox>
#include <QLabel>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <functional>
namespace {QString zh(const char* s){return QString::fromUtf8(s);}}
struct SecondaryBoxWidget::Fields {
    QCheckBox *enabled{},*reconnect{};
    QComboBox *method{},*transport{};
    QLineEdit *port{},*ip{},*uuid{};
    QSpinBox *baud{},*udp{},*monitor{},*key{};
    QWidget *panel{},*serialRow{},*baudRow{},*ipRow{},*udpRow{},*uuidRow{},*monitorRow{},*keyRow{},*transportRow{};
    std::function<void()> visibility;
    QLabel* status{};QPushButton* connect{};bool loading=false;
};
SecondaryBoxWidget::SecondaryBoxWidget(QWidget* parent):QWidget(parent),m(new Fields) {
    // The fields are owned by Qt; dispose the pointer-only bookkeeping with this widget.
    connect(this,&QObject::destroyed,[fields=m]{delete fields;});
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);
    auto* card=new CardWidget(zh(u8"键盘副盒子（独立连接）"),QStringLiteral("keyboard"));layout->addWidget(card);
    m->enabled=new QCheckBox(zh(u8"启用副盒子，所有键盘输出交给这台"));m->enabled->setObjectName("secondaryBoxEnabled");card->contentLayout()->addWidget(m->enabled);
    auto* hint=new QLabel(zh(u8"主盒子负责鼠标移动、鼠标键与滚轮，副盒子负责键盘注入、键盘热键回读与屏蔽。两台 Janus 可在 Janus 控制页分别设置手柄映射；修改连接参数后点击连接。副盒子断开时键盘输出暂停，具体功能取决于该盒子协议提供的能力。"));hint->setWordWrap(true);card->contentLayout()->addWidget(hint);
    m->panel=new QWidget;auto* form=new QVBoxLayout(m->panel);form->setContentsMargins(0,0,0,0);card->contentLayout()->addWidget(m->panel);
    m->method=new QComboBox;m->method->setObjectName("secondaryBoxMethod");
    for(const auto& name:mouse_driver::backendNames())m->method->addItem(QString::fromStdString(name),QString::fromStdString(name));
    form->addWidget(FormKit::fieldRow(zh(u8"键盘盒子类型"),m->method));
    m->transport=new QComboBox;m->transport->addItem(zh(u8"串口"),"serial");m->transport->addItem(zh(u8"网络 UDP"),"udp");
    m->transportRow=FormKit::fieldRow(zh(u8"Janus 连接方式"),m->transport);form->addWidget(m->transportRow);
    auto edit=[&](const char* title,QLineEdit*& field,QWidget*& row){field=new QLineEdit;row=FormKit::fieldRow(zh(title),field);form->addWidget(row);};
    auto number=[&](const char* title,QSpinBox*& field,QWidget*& row,int lo,int hi){field=new QSpinBox;field->setRange(lo,hi);row=FormKit::fieldRow(zh(title),field);form->addWidget(row);};
    edit(u8"副盒子控制串口",m->port,m->serialRow);m->port->setPlaceholderText("COM5");
    number(u8"波特率",m->baud,m->baudRow,115200,10000000);
    edit(u8"副盒子 IP",m->ip,m->ipRow);number(u8"UDP 端口",m->udp,m->udpRow,1,65535);
    edit(u8"UUID",m->uuid,m->uuidRow);number(u8"监听端口",m->monitor,m->monitorRow,1,65535);number(u8"连接 Key",m->key,m->keyRow,0,255);
    m->status=new QLabel;m->status->setWordWrap(true);m->status->setTextFormat(Qt::PlainText);card->contentLayout()->addWidget(m->status);
    m->connect=new QPushButton(zh(u8"连接 / 重连键盘副盒子"));card->contentLayout()->addWidget(m->connect);
    m->reconnect=new QCheckBox(zh(u8"Janus 连续 3 次健康查询失败后自动重连（两台分别检查）"));card->contentLayout()->addWidget(m->reconnect);
    auto* logHint=new QLabel(zh(u8"重连及错误计数记录在 logs/janus_connection.log。连接与健康查询在后台运行。"));logHint->setWordWrap(true);card->contentLayout()->addWidget(logHint);
    const auto visibility=[this]{
        const auto type=m->method->currentData().toString();const bool janus=type=="JANUS",windows=type=="WINDOWS";
        const bool network=type=="KMBOXNET"||type=="CAT"||type=="DHZBOX_MINI"||(janus&&m->transport->currentData()=="udp");
        m->panel->setVisible(m->enabled->isChecked());m->transportRow->setVisible(janus);
        m->serialRow->setVisible(!network&&!windows);m->baudRow->setVisible(!network&&!windows&&type!="CPBOX");
        m->ipRow->setVisible(network);m->udpRow->setVisible(network);
        m->uuidRow->setVisible(type=="KMBOXNET"||type=="CAT");m->monitorRow->setVisible(type=="CAT");m->keyRow->setVisible(type=="DHZBOX_MINI");
    };
    m->visibility=visibility;
    const auto commit=[this,visibility]{
        if(m->loading)return;
        {std::lock_guard lock(configMutex);auto& box=config.secondary_box;
         box.enabled=m->enabled->isChecked();box.method=m->method->currentData().toString().toStdString();
         if(box.method=="JANUS"){box.janus_transport=m->transport->currentData().toString().toStdString();box.janus_port=m->port->text().trimmed().toStdString();box.janus_baudrate=m->baud->value();box.janus_ip=m->ip->text().trimmed().toStdString();box.janus_ip_port=m->udp->value();}
         else {box.port=m->port->text().trimmed().toStdString();box.baud=m->baud->value();box.ip=m->ip->text().trimmed().toStdString();box.udp_port=m->udp->value();}
         box.uuid=m->uuid->text().trimmed().toStdString();box.monitor_port=m->monitor->value();box.key=m->key->value();config.janus_auto_reconnect=m->reconnect->isChecked();}
        ConfigBridge::instance().markDirty();visibility();
    };
    // Change backend first, reload its saved endpoint, then continue normal editing.
    connect(m->method,&QComboBox::currentIndexChanged,this,[this]{if(m->loading)return;{std::lock_guard lock(configMutex);config.secondary_box.method=m->method->currentData().toString().toStdString();}ConfigBridge::instance().markDirty();load();});
    connect(m->enabled,&QCheckBox::toggled,this,commit);connect(m->reconnect,&QCheckBox::toggled,this,commit);
    connect(m->transport,&QComboBox::currentIndexChanged,this,commit);
    for(auto* field:{m->port,m->ip,m->uuid})connect(field,&QLineEdit::editingFinished,this,commit);
    for(auto* field:{m->baud,m->udp,m->monitor,m->key})connect(field,&QSpinBox::valueChanged,this,commit);
    connect(m->connect,&QPushButton::clicked,this,[this,commit]{commit();HardwareActions::instance().run(zh(u8"连接键盘副盒子"),[]{
        reconnectKeyboardDevice();std::lock_guard lock(inputDeviceMutex);
        const bool ok=secondaryInputDriver&&secondaryInputDriver->isOpen();
        return HardwareActions::Result{ok,ok?zh(u8"键盘副盒子已连接"):QString::fromStdString(secondaryInputLastError)};
    });});
    connect(&ConfigManager::instance(),&ConfigManager::configLoaded,this,[this]{load();});
    auto* timer=new QTimer(this);timer->setInterval(500);connect(timer,&QTimer::timeout,this,[this]{
        const bool busy=HardwareActions::instance().busy();m->panel->setEnabled(!busy);m->enabled->setEnabled(!busy);m->connect->setEnabled(!busy);
        std::unique_lock lock(inputDeviceMutex,std::try_to_lock);if(!lock.owns_lock())return;
        const bool open=secondaryInputDriver&&secondaryInputDriver->isOpen();
        QString state=open?zh(u8"键盘副盒子：已连接"):zh(u8"键盘副盒子：未连接");
        if(auto* driver=dynamic_cast<mouse_driver::JanusDriver*>(secondaryInputDriver.get());open && driver) {
            const int usb=driver->usbOutputState();
            state += usb<0 ? zh(u8" · USB 输出待确认") : usb ? zh(u8" · USB 输出已枚举") : zh(u8" · USB 输出未枚举");
            state += driver->connection()->pushValid() ? zh(u8" · 按键回读就绪") : zh(u8" · 等待按键回读");
            if(!driver->serialFallbackMessage().empty())state+=QStringLiteral("\n")+
                zh(u8"当前使用已验证的 %1 波特率。 ").arg(driver->serialBaud())+
                QString::fromStdString(driver->serialFallbackMessage());
        }
        if(!secondaryInputLastError.empty())state+=QStringLiteral("\n")+QString::fromStdString(secondaryInputLastError);
        m->status->setText(state);
        m->status->setStyleSheet(open?"color:#22C55E":"color:#ABA697");
    });timer->start();load();visibility();
}
void SecondaryBoxWidget::load(){
    const auto cfg=runtime_config::read();const auto& box=cfg->secondary_box;m->loading=true;
    m->enabled->setChecked(box.enabled);m->method->setCurrentIndex(qMax(0,m->method->findData(QString::fromStdString(box.method))));
    const bool janus=box.method=="JANUS";m->transport->setCurrentIndex(box.janus_transport=="udp"?1:0);
    m->port->setText(QString::fromStdString(janus?box.janus_port:box.port));m->baud->setValue(janus?box.janus_baudrate:box.baud);
    m->ip->setText(QString::fromStdString(janus?box.janus_ip:box.ip));m->udp->setValue(janus?box.janus_ip_port:box.udp_port);
    m->uuid->setText(QString::fromStdString(box.uuid));m->monitor->setValue(box.monitor_port);m->key->setValue(box.key);
    m->reconnect->setChecked(cfg->janus_auto_reconnect);m->loading=false;
    // The transport signal also updates row visibility while loading.
    m->panel->setVisible(box.enabled);if(m->visibility)m->visibility();
}
void SecondaryBoxWidget::useNetworkTarget(const QString& ip,int port){
    {std::lock_guard lock(configMutex);auto& box=config.secondary_box;box.enabled=true;box.method="JANUS";box.janus_transport="udp";box.janus_ip=ip.toStdString();box.janus_ip_port=port;}
    ConfigBridge::instance().markDirty();load();
}
