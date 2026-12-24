#include "widgets/GamepadTestWidget.h"
#include "widgets/GamepadArtwork.h"
#include <QApplication>
#include <QButtonGroup>
#include <QEvent>
#include <QElapsedTimer>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLibrary>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>
#include <array>
#include <cmath>
#include <functional>
#include <windows.h>
#include <Xinput.h>

namespace {
QString zh(const char* s) { return QString::fromUtf8(s); }
constexpr auto green = "#20c997";
double axis(SHORT value) { return value < 0 ? value / 32768.0 : value / 32767.0; }
QPointF stick(SHORT x, SHORT y) { return {axis(x), axis(y)}; }
QString pairText(const QPointF& p) { return QStringLiteral("%1, %2").arg(p.x(),0,'f',3).arg(p.y(),0,'f',3); }
class Canvas final : public QWidget {
public:
    explicit Canvas(QWidget* parent) : QWidget(parent) { setMinimumSize(660,320); }
    std::function<void(QPainter&)> draw;
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);p.setRenderHint(QPainter::Antialiasing);
        const double scale=qMin(width()/1080.0,height()/500.0);
        p.translate((width()-1080*scale)/2,(height()-500*scale)/2);p.scale(scale,scale);
        if(draw)draw(p);
    }
};
}

struct GamepadTestWidget::Impl {
    using GetState = DWORD (WINAPI*)(DWORD,XINPUT_STATE*);
    using SetState = DWORD (WINAPI*)(DWORD,XINPUT_VIBRATION*);
    GamepadTestWidget* owner;
    QLibrary library;
    GetState get{};SetState set{};
    QTimer poll, vibration, pulse;
    QElapsedTimer discovery;
    int pulseStep=0;
    Canvas* canvas{};QLabel *status{},*rumbleStatus{};
    std::array<QPushButton*,4> playerButtons{};
    std::array<QPushButton*,5> rumble{};
    std::array<bool,4> present{};
    XINPUT_GAMEPAD state{};
    int slot=0,rumbleSlot=-1;
    bool connected=false;
    std::array<QPolygonF,2> trails;
    explicit Impl(GamepadTestWidget* widget) : owner(widget) {}
    void stop() {
        vibration.stop();
        pulse.stop();
        if(set && rumbleSlot>=0) { XINPUT_VIBRATION off{};set(static_cast<DWORD>(rumbleSlot),&off); }
        rumbleSlot=-1;
    }
    void sample() {
        XINPUT_STATE selected{};
        const bool scan=!discovery.isValid() || discovery.elapsed()>=1000;
        if(scan)discovery.start();
        for(int i=0;i<4;i++) {
            if(i!=slot && !scan)continue;
            XINPUT_STATE value{};
            present[i]=get && get(i,&value)==ERROR_SUCCESS;
            playerButtons[i]->setText(QStringLiteral("P%1 · %2").arg(i+1).arg(present[i]?zh(u8"已连接"):zh(u8"未连接")));
            if(i==slot && present[i])selected=value;
        }
        const bool wasConnected=connected;connected=present[slot];
        state=connected?selected.Gamepad:XINPUT_GAMEPAD{};
        if(!connected) { stop();trails={}; }
        if(wasConnected!=connected)trails={};
        for(auto* b:rumble)b->setEnabled(connected && set);
        if(!get)status->setText(zh(u8"Windows XInput 不可用，无法读取手柄。"));
        else if(connected)status->setText(zh(u8"正在读取本机 P%1 的真实 XInput 输入。其他实体手柄也会占用 P1–P4，请选择 Janus 对应槽位。").arg(slot+1));
        else status->setText(zh(u8"本机 P%1 未检测到 XInput 手柄。若 Windows 报代码 43 / 请求设备描述符失败，需先解决 USB 枚举；串口连接成功不代表手柄已识别。").arg(slot+1));
        if(connected) {
            const std::array<QPointF,2> points={stick(state.sThumbLX,state.sThumbLY),stick(state.sThumbRX,state.sThumbRY)};
            for(int i=0;i<2;i++) { trails[i]<<points[i];if(trails[i].size()>120)trails[i].removeFirst(); }
        }
        poll.setInterval(connected?16:250);canvas->update();
    }
    void vibrate(int preset) {
        stop();if(!connected || !set)return;
        XINPUT_VIBRATION value{};
        value.wLeftMotorSpeed=preset==1?0:static_cast<WORD>(preset==2?65535:42000);
        value.wRightMotorSpeed=preset==0?0:static_cast<WORD>(preset==2?65535:42000);
        if(set(slot,&value)!=ERROR_SUCCESS) { rumbleStatus->setText(zh(u8"震动命令失败，设备可能已断开。"));return; }
        rumbleSlot=slot;vibration.start(preset==2?250:600);
        if(preset==3){pulseStep=0;pulse.start(100);vibration.start(700);}
        rumbleStatus->setText(zh(u8"命令已发送。Janus 无实体电机；真实手柄的震感需实际确认。"));
    }
    void draw(QPainter& p) {
        const QColor ink("#F0EDE6"),muted("#8E887A"),blue("#D5B56B");
        auto text=[&](QRectF r,const QString& t,int size=12,QColor color=QColor("#F0EDE6"),int align=Qt::AlignLeft|Qt::AlignVCenter) {
            QFont f=owner->font();f.setPixelSize(size);p.setFont(f);p.setPen(color);p.drawText(r,align,t);
        };
        auto card=[&](QRectF r,const QString& title,const QString& sub,QColor accent) {
            p.setPen(QPen(QColor("#302E28"),1));p.setBrush(QColor("#19191C"));p.drawRoundedRect(r,22,22);
            text({r.x()+20,r.y()+16,r.width()-40,24},title,17,accent);
            text({r.x()+20,r.y()+41,r.width()-40,20},sub,11,muted);
        };
        card({0,0,510,500},zh(u8"手柄可视化"),connected?zh(u8"P%1 · 按下的按键亮蓝色").arg(slot+1):zh(u8"等待 Windows 识别手柄"),blue);
        card({530,0,265,240},zh(u8"摇杆测试"),zh(u8"轨迹与原始坐标 · 不扣除死区"),QColor(green));
        card({815,0,265,240},zh(u8"扳机键"),zh(u8"线性压力 0–1"),QColor("#D5B56B"));
        card({530,260,265,240},zh(u8"震动测试"),zh(u8"Dual Motor · 使用下方测试按钮"),QColor("#D5B56B"));
        card({815,260,265,240},zh(u8"漂移检测"),zh(u8"松开摇杆后观察中心偏移"),QColor("#D5B56B"));
        const QRectF artwork(20,140,470,352.5);GamepadArtwork::draw(p,artwork);
        const QPointF left=stick(state.sThumbLX,state.sThumbLY),right=stick(state.sThumbRX,state.sThumbRY);
        auto pressed=[&](int id,WORD mask){if(!connected || !(state.wButtons&mask))return;const auto at=GamepadArtwork::point(id,artwork);p.setBrush(QColor(213,181,107,65));p.setPen(QPen(blue,2));p.drawEllipse(at,id<4?8:16,id<4?8:16);};
        pressed(0,XINPUT_GAMEPAD_DPAD_UP);pressed(1,XINPUT_GAMEPAD_DPAD_DOWN);pressed(2,XINPUT_GAMEPAD_DPAD_LEFT);pressed(3,XINPUT_GAMEPAD_DPAD_RIGHT);
        pressed(4,XINPUT_GAMEPAD_START);pressed(5,XINPUT_GAMEPAD_BACK);pressed(6,XINPUT_GAMEPAD_LEFT_THUMB);pressed(7,XINPUT_GAMEPAD_RIGHT_THUMB);
        pressed(8,XINPUT_GAMEPAD_LEFT_SHOULDER);pressed(9,XINPUT_GAMEPAD_RIGHT_SHOULDER);
        pressed(12,XINPUT_GAMEPAD_A);pressed(13,XINPUT_GAMEPAD_B);pressed(14,XINPUT_GAMEPAD_X);pressed(15,XINPUT_GAMEPAD_Y);
        if(connected){for(int i=0;i<2;i++){const auto value=i?right:left;const auto at=GamepadArtwork::point(i?101:100,artwork);p.setPen(QPen(QColor(green),1));p.setBrush(QColor(32,201,151,40));p.drawEllipse(at,25,25);p.setBrush(QColor(green));p.drawEllipse(at+QPointF(value.x()*12,-value.y()*12),3,3);}}
        for(int i=0;i<2;i++)if(connected && (i?state.bRightTrigger:state.bLeftTrigger)){const auto at=GamepadArtwork::point(i?17:16,artwork);p.setPen(QPen(blue,2));p.setBrush(QColor(213,181,107,60));p.drawEllipse(at,18,10);}
        text({50,85,410,23},zh(u8"按下按键亮金色 · 摇杆位置实时显示"),12,muted,Qt::AlignCenter);
        text({50,465,410,23},zh(u8"Guide 键由系统保留，标准 XInput 不提供其状态"),11,muted,Qt::AlignCenter);
        auto scope=[&](QPointF at,double radius,QPointF value,const QPolygonF* trail) {
            p.setPen(QPen(QColor("#35332D"),1));p.setBrush(QColor("#222226"));p.drawEllipse(at,radius,radius);
            p.drawLine(at+QPointF(-radius,0),at+QPointF(radius,0));p.drawLine(at+QPointF(0,-radius),at+QPointF(0,radius));
            if(trail) {
                QPolygonF line;for(auto pt:*trail)line<<at+QPointF(pt.x()*radius,-pt.y()*radius);
                p.setPen(QPen(QColor("#387262"),1));p.drawPolyline(line);
            }
            if(connected) {p.setBrush(QColor(green));p.setPen(Qt::NoPen);p.drawEllipse(at+QPointF(value.x()*radius,-value.y()*radius),5,5);}
        };
        scope({600,125},44,left,&trails[0]);scope({724,125},44,right,&trails[1]);
        text({550,179,100,20},QStringLiteral("LS"),12,ink,Qt::AlignCenter);
        text({674,179,100,20},QStringLiteral("RS"),12,ink,Qt::AlignCenter);
        text({545,202,110,20},connected?pairText(left):QStringLiteral("—"),11,muted,Qt::AlignCenter);
        text({669,202,110,20},connected?pairText(right):QStringLiteral("—"),11,muted,Qt::AlignCenter);
        for(int i=0;i<2;i++) {
            QRectF r(850+i*112,75,76,125);p.setBrush(QColor("#222226"));p.setPen(QColor("#35332D"));p.drawRoundedRect(r,9,9);
            const double pressure=(i?state.bRightTrigger:state.bLeftTrigger)/255.0;
            p.setBrush(QColor("#D5B56B"));p.setPen(Qt::NoPen);p.drawRoundedRect(QRectF(r.x()+2,r.bottom()-pressure*(r.height()-4)-2,r.width()-4,pressure*(r.height()-4)),6,6);
            text(r,connected?QString::number(pressure,'f',2):QStringLiteral("—"),14,ink,Qt::AlignCenter);
            text({r.x(),205,r.width(),22},i?QStringLiteral("RT / R2"):QStringLiteral("LT / L2"),12,ink,Qt::AlignCenter);
        }
        text({550,335,225,28},rumbleSlot>=0?zh(u8"◎ 正在测试 ◎"):zh(u8"◎"),30,rumbleSlot>=0?QColor("#D5B56B"):muted,Qt::AlignCenter);
        text({550,375,225,22},connected?zh(u8"P%1 已连接").arg(slot+1):zh(u8"等待手柄连接"),16,connected?QColor(green):muted,Qt::AlignCenter);
        text({550,410,225,22},zh(u8"采样显示约 60 FPS"),12,muted,Qt::AlignCenter);
        text({550,444,225,22},zh(u8"Janus 无实体震动电机"),11,muted,Qt::AlignCenter);
        scope({890,374},42,left,nullptr);scope({1007,374},42,right,nullptr);
        for(int i=0;i<2;i++) {
            const auto value=i?right:left;const double offset=std::hypot(value.x(),value.y());
            text({830+i*117.0,427,115,20},connected?QStringLiteral("%1 %2%").arg(i?"RS":"LS").arg(offset*100,0,'f',1):QStringLiteral("—"),12,muted,Qt::AlignCenter);
            text({830+i*117.0,455,115,22},!connected?zh(u8"等待输入"):offset<=0.08?zh(u8"中心范围内"):zh(u8"偏离中心"),12,offset<=0.08?QColor(green):QColor("#D5B56B"),Qt::AlignCenter);
        }
    }
};

GamepadTestWidget::GamepadTestWidget(QWidget* parent) : QWidget(parent),m(std::make_unique<Impl>(this)) {
    wchar_t directory[MAX_PATH]{};
    if(GetSystemDirectoryW(directory,MAX_PATH)) {
        for(const auto* name:{"xinput1_4.dll","xinput1_3.dll","xinput9_1_0.dll"}) {
            m->library.setFileName(QString::fromWCharArray(directory)+QLatin1Char('/')+QString::fromLatin1(name));
            if(m->library.load()) {
                m->get=reinterpret_cast<Impl::GetState>(m->library.resolve("XInputGetState"));
                m->set=reinterpret_cast<Impl::SetState>(m->library.resolve("XInputSetState"));
                if(m->get)break;m->library.unload();
            }
        }
    }
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(12,12,12,12);layout->setSpacing(10);
    auto* toolbar=new QHBoxLayout;auto* group=new QButtonGroup(this);
    for(int i=0;i<4;i++) {
        auto* button=new QPushButton(QStringLiteral("P%1").arg(i+1));button->setCheckable(true);group->addButton(button,i);m->playerButtons[i]=button;toolbar->addWidget(button);
        connect(button,&QPushButton::clicked,this,[this,i]{m->stop();m->slot=i;m->trails={};m->discovery.invalidate();m->sample();});
    }
    m->playerButtons[0]->setChecked(true);toolbar->addStretch();
    auto* reset=new QPushButton(zh(u8"清除摇杆轨迹"));toolbar->addWidget(reset);connect(reset,&QPushButton::clicked,this,[this]{m->trails={};m->canvas->update();});
    layout->addLayout(toolbar);m->status=new QLabel;m->status->setWordWrap(true);m->status->setMinimumHeight(40);layout->addWidget(m->status);
    m->canvas=new Canvas(this);m->canvas->draw=[this](QPainter& painter){m->draw(painter);};layout->addWidget(m->canvas,1);
    auto* row=new QHBoxLayout;row->addWidget(new QLabel(zh(u8"双马达震动测试")));
    const QStringList names={zh(u8"重震 0.6s"),zh(u8"轻震 0.6s"),zh(u8"爆发 0.25s"),zh(u8"脉冲 0.7s"),zh(u8"停止震动")};
    for(int i=0;i<5;i++) { auto* b=new QPushButton(names[i]);b->setObjectName(QStringLiteral("rumble%1").arg(i));m->rumble[i]=b;row->addWidget(b);connect(b,&QPushButton::clicked,this,[this,i]{if(i==4)m->stop();else m->vibrate(i);}); }
    layout->addLayout(row);m->rumbleStatus=new QLabel(zh(u8"Janus 没有实体电机。发送成功只表示系统接受命令，不表示有实际震感。"));m->rumbleStatus->setWordWrap(true);layout->addWidget(m->rumbleStatus);
    auto* note=new QLabel(zh(u8"测试读取运行本程序的这台电脑。若 Janus 的手柄 USB 接在另一台电脑，请在那台电脑用 joy.cpl 验证。漂移以原始摇杆半径 8% 为参考，按住摇杆时偏移属于正常输入。"));note->setWordWrap(true);layout->addWidget(note);
    m->vibration.setSingleShot(true);connect(&m->vibration,&QTimer::timeout,this,[this]{m->stop();});
    connect(&m->pulse,&QTimer::timeout,this,[this]{
        if(!m->set || m->rumbleSlot<0)return;
        XINPUT_VIBRATION value{};if(++m->pulseStep%2){value.wLeftMotorSpeed=42000;value.wRightMotorSpeed=42000;}
        if(m->set(m->rumbleSlot,&value)!=ERROR_SUCCESS)m->stop();
    });
    connect(&m->poll,&QTimer::timeout,this,[this]{m->sample();});
    connect(qApp,&QApplication::applicationStateChanged,this,[this](Qt::ApplicationState state){if(state!=Qt::ApplicationActive)m->stop();});
    m->sample();
}
GamepadTestWidget::~GamepadTestWidget() { m->poll.stop();m->stop(); }
void GamepadTestWidget::showEvent(QShowEvent* event) { QWidget::showEvent(event);m->sample();m->poll.start(); }
void GamepadTestWidget::hideEvent(QHideEvent* event) { m->poll.stop();m->stop();QWidget::hideEvent(event); }
void GamepadTestWidget::changeEvent(QEvent* event) { if(event->type()==QEvent::ActivationChange && !window()->isActiveWindow())m->stop();QWidget::changeEvent(event); }
