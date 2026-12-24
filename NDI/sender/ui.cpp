#include "desktop.h"
#include "style/Theme.h"
#include <bcrypt.h>
#include <wincrypt.h>
#include <ws2tcpip.h>
#include <timeapi.h>
#include <filesystem>
#include <fstream>
#include <thread>
#include <QButtonGroup>
#include <QCloseEvent>
#include <QClipboard>
#include <QDir>
#include <QFile>
#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScreen>
#include <QSpinBox>
#include <QTextDocument>
#include <QVBoxLayout>

namespace sender {
namespace {
constexpr wchar_t Registry[] = L"Software\\Apotheosis\\NdiSender";
std::wstring wide(const std::string& value) {
    const int n=MultiByteToWideChar(CP_UTF8,0,value.data(),int(value.size()),nullptr,0);
    std::wstring result(n,L'\0'); if(n) MultiByteToWideChar(CP_UTF8,0,value.data(),int(value.size()),result.data(),n); return result;
}
std::wstring readString(const wchar_t* name,const wchar_t* fallback=L"") {
    DWORD bytes=0; if(RegGetValueW(HKEY_CURRENT_USER,Registry,name,RRF_RT_REG_SZ,nullptr,nullptr,&bytes)!=ERROR_SUCCESS) return fallback;
    std::wstring value(bytes/sizeof(wchar_t),L'\0'); if(RegGetValueW(HKEY_CURRENT_USER,Registry,name,RRF_RT_REG_SZ,nullptr,value.data(),&bytes)!=ERROR_SUCCESS) return fallback;
    value.resize(wcslen(value.c_str())); return value;
}
int readInt(const wchar_t* name,int fallback) {
    DWORD value=0,bytes=sizeof(value); return RegGetValueW(HKEY_CURRENT_USER,Registry,name,RRF_RT_REG_DWORD,nullptr,&value,&bytes)==ERROR_SUCCESS?int(value):fallback;
}
void writeString(HKEY key,const wchar_t* name,const std::wstring& value) {
    if(RegSetValueExW(key,name,0,REG_SZ,reinterpret_cast<const BYTE*>(value.c_str()),DWORD((value.size()+1)*sizeof(wchar_t)))!=ERROR_SUCCESS) throw std::runtime_error("Cannot save sender settings");
}
std::vector<BYTE> unhex(const std::wstring& text) {
    if(text.size()%2) throw std::runtime_error("Invalid key"); std::vector<BYTE> bytes(text.size()/2);
    auto digit=[](wchar_t c){ if(c>=L'0'&&c<=L'9') return c-L'0'; if(c>=L'a'&&c<=L'f') return c-L'a'+10; if(c>=L'A'&&c<=L'F') return c-L'A'+10; throw std::runtime_error("Key must use hexadecimal digits"); };
    for(size_t i=0;i<bytes.size();++i) bytes[i]=BYTE(digit(text[i*2])*16+digit(text[i*2+1])); return bytes;
}
std::wstring hex(const BYTE* bytes,size_t size) {
    constexpr wchar_t digits[]=L"0123456789abcdef"; std::wstring value(size*2,L'0');
    for(size_t i=0;i<size;++i) { value[i*2]=digits[bytes[i]>>4]; value[i*2+1]=digits[bytes[i]&15]; } return value;
}
std::wstring decryptKey(const std::wstring& encrypted) {
    if(encrypted.empty()) return {}; auto bytes=unhex(encrypted); DATA_BLOB input{DWORD(bytes.size()),bytes.data()},output{};
    if(!CryptUnprotectData(&input,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&output)) return {};
    const auto key=output.cbData==32?hex(output.pbData,output.cbData):L"";
    SecureZeroMemory(output.pbData,output.cbData); LocalFree(output.pbData); return key;
}
std::filesystem::path executable() { wchar_t path[32768]{}; GetModuleFileNameW(nullptr,path,DWORD(std::size(path))); return path; }

QIcon chevronIcon(bool expanded) {
    constexpr int px = 14;
    const qreal dpr = 2.0;
    QPixmap pm(qRound(px * dpr), qRound(px * dpr));
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QColor(0xB5, 0xAF, 0xA3), 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    QPainterPath path;
    if (expanded) {
        path.moveTo(3.5, 5.2);
        path.lineTo(7.0, 8.8);
        path.lineTo(10.5, 5.2);
    } else {
        path.moveTo(5.2, 3.5);
        path.lineTo(8.8, 7.0);
        path.lineTo(5.2, 10.5);
    }
    p.drawPath(path);
    return QIcon(pm);
}
QLabel* label(const QString& text,const char* kind=nullptr) {
    auto* value=new QLabel(text); if(kind) value->setProperty("class",kind); return value;
}
QFrame* card(QVBoxLayout*& layout,const QString& title) {
    auto* value=new QFrame; value->setObjectName("card"); layout=new QVBoxLayout(value);
    layout->setContentsMargins(16,14,16,16); layout->setSpacing(12);
    auto* heading=label(title); heading->setObjectName("cardTitle"); layout->addWidget(heading); return value;
}
QWidget* field(const QString& title,QWidget* editor) {
    auto* value=new QWidget; auto* layout=new QVBoxLayout(value); layout->setContentsMargins(0,0,0,0); layout->setSpacing(6);
    layout->addWidget(label(title,"secondary")); layout->addWidget(editor); return value;
}
class Window final : public QWidget {
public:
    HANDLE stop=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    std::thread worker;
    bool running=false,persistMode=true;
    QLineEdit *name=nullptr,*peer=nullptr,*key=nullptr;
    QComboBox *role=nullptr,*monitor=nullptr,*format=nullptr;
    QSpinBox *side=nullptr,*fps=nullptr;
    QPushButton *buffered=nullptr,*latest=nullptr,*start=nullptr,*stopButton=nullptr,*capture=nullptr;
    QWidget* securityBody=nullptr;
    QLabel *modeHint=nullptr,*fpsTitle=nullptr,*status=nullptr,*sendValue=nullptr,*freshValue=nullptr,*repeatValue=nullptr,*waitValue=nullptr,*ageHint=nullptr;
    QPlainTextEdit* log=nullptr;
    std::vector<QWidget*> locked;
    explicit Window(bool selfTest) : persistMode(!selfTest) {
        if(!stop) throw std::runtime_error("Cannot create stop event");
        setObjectName("centralWidget"); setWindowTitle("Apotheosis · NDI 发射器");
        const auto available=QGuiApplication::primaryScreen()->availableGeometry().size()-QSize(64,64);
        setMinimumSize(std::min(760,available.width()),std::min(620,available.height()));
        resize(std::min(940,available.width()),std::min(940,available.height()));
        auto* outer=new QVBoxLayout(this); outer->setContentsMargins(0,0,0,0);
        auto* scroll=new QScrollArea; scroll->setWidgetResizable(true); scroll->setFrameShape(QFrame::NoFrame); outer->addWidget(scroll);
        auto* content=new QWidget; content->setObjectName("centralWidget"); scroll->setWidget(content);
        auto* root=new QVBoxLayout(content); root->setContentsMargins(24,20,24,20); root->setSpacing(14);
        auto* header=new QHBoxLayout; auto* logo=new QLabel; logo->setPixmap(QPixmap(":/assets/apotheosis_logo.png").scaled(44,44,Qt::KeepAspectRatio,Qt::SmoothTransformation)); header->addWidget(logo);
        auto* titles=new QVBoxLayout; titles->setSpacing(3); auto* title=label("Apotheosis"); title->setStyleSheet("font-size:22px;font-weight:500;"); titles->addWidget(title); titles->addWidget(label("NDI 桌面发射器 / MODE-20261014-8","secondary")); header->addLayout(titles); header->addStretch();
        status=label("待机"); status->setObjectName("senderStatus"); header->addWidget(status); root->addLayout(header);
        QVBoxLayout* modeLayout=nullptr; root->addWidget(card(modeLayout,"发送模式")); auto* modes=new QHBoxLayout;
        buffered=new QPushButton("小缓存 · 固定节拍"); latest=new QPushButton("最新帧 · 即到即发"); auto* group=new QButtonGroup(this);
        for(auto* button:{buffered,latest}) { button->setObjectName("modeButton"); button->setCheckable(true); button->setMinimumHeight(30); group->addButton(button); modes->addWidget(button); locked.push_back(button); }
        modeLayout->addLayout(modes); modeHint=label("","secondary"); modeHint->setWordWrap(true); modeHint->setMinimumHeight(34); modeLayout->addWidget(modeHint);
        auto* metrics=new QHBoxLayout; metrics->setSpacing(12);
        auto metric=[&](const QString& heading,QLabel*& value,const QString& unit) {
            auto* frame=new QFrame; frame->setObjectName("metricCard"); auto* layout=new QVBoxLayout(frame); layout->setContentsMargins(14,12,14,12); layout->setSpacing(5); layout->addWidget(label(heading,"secondary"));
            auto* row=new QHBoxLayout; value=label("—"); value->setObjectName("metricValue"); row->addWidget(value); row->addWidget(label(unit,"hint")); row->addStretch(); layout->addLayout(row); metrics->addWidget(frame,1);
        };
        metric("总发送",sendValue,"fps"); metric("新帧",freshValue,"fps"); metric("重复帧",repeatValue,"fps"); metric("发送等待 · 平均",waitValue,"ms"); root->addLayout(metrics);
        QVBoxLayout* videoLayout=nullptr; root->addWidget(card(videoLayout,"视频采集")); auto* grid=new QGridLayout; grid->setHorizontalSpacing(14); grid->setVerticalSpacing(12);
        name=new QLineEdit(QString::fromStdWString(readString(L"Name",L"Apotheosis"))); name->setMaxLength(200);
        format=new QComboBox; format->addItems({"UYVY · CPU 转色","RGB · 直接裁切"}); format->setCurrentIndex(readString(L"CaptureFormat",L"UYVY")==L"UYVY"?0:1);
        grid->addWidget(field("源名称",name),0,0,1,2); grid->addWidget(field("图像格式",format),0,2,1,2);
        monitor=new QComboBox;
        try { const auto displays=monitors(); for(size_t i=0;i<displays.size();++i) { const auto& m=displays[i]; const auto& r=m.desc.DesktopCoordinates; monitor->addItem(QString("%1 · %2 · %3 × %4").arg(i).arg(QString::fromWCharArray(m.desc.DeviceName)).arg(r.right-r.left).arg(r.bottom-r.top)); }
            monitor->setCurrentIndex(std::clamp(readInt(L"Monitor",0),0,std::max(0,monitor->count()-1)));
        } catch(const std::exception&) { monitor->addItem("显示器查询失败"); monitor->setCurrentIndex(-1); }
        side=new QSpinBox; side->setRange(0,4096); side->setSingleStep(2); side->setSpecialValueText("全屏"); side->setValue(readInt(L"Size",416));
        fps=new QSpinBox; fps->setRange(1,240); fps->setValue(readInt(L"Fps",240)); grid->addWidget(field("显示器",monitor),1,0,1,2); grid->addWidget(field("中心区域边长 · px",side),1,2);
        auto* fpsField=field("输出 FPS",fps); fpsTitle=fpsField->findChild<QLabel*>(); grid->addWidget(fpsField,1,3); videoLayout->addLayout(grid); locked.insert(locked.end(),{name,format,monitor,side,fps});
        (readString(L"SendMode",L"Buffered")==L"Latest"?latest:buffered)->setChecked(true);
        for(auto* button:{buffered,latest}) connect(button,&QPushButton::clicked,this,[this]{ updateMode(); if(persistMode) { try { HKEY handle=nullptr; if(RegCreateKeyExW(HKEY_CURRENT_USER,Registry,0,nullptr,0,KEY_SET_VALUE,nullptr,&handle,nullptr)!=ERROR_SUCCESS) throw std::runtime_error("Cannot save sender mode"); struct Close{HKEY key;~Close(){RegCloseKey(key);}} close{handle}; writeString(handle,L"SendMode",latest->isChecked()?L"Latest":L"Buffered"); } catch(const std::exception& e){ showError(e); } } });
        updateMode();
        auto* actions=new QHBoxLayout; start=new QPushButton("开始发送"); start->setProperty("class","primary"); stopButton=new QPushButton("停止发送"); capture=new QPushButton("纯采集自检 · 10 秒"); actions->addWidget(start); actions->addWidget(stopButton); actions->addStretch(); actions->addWidget(capture); root->addLayout(actions); locked.insert(locked.end(),{start,capture});
        connect(start,&QPushButton::clicked,this,[this]{ launch("Send"); }); connect(capture,&QPushButton::clicked,this,[this]{ launch("Capture"); }); connect(stopButton,&QPushButton::clicked,this,[this]{ SetEvent(stop); status->setText("正在停止…"); stopButton->setEnabled(false); });
        QVBoxLayout* securityLayout=nullptr; root->addWidget(card(securityLayout,"连接与加密")); auto* toggle=new QPushButton("展开连接配置与共享密钥"); toggle->setIconSize(QSize(14,14)); securityLayout->addWidget(toggle);
        toggle->setObjectName("securityToggle"); securityBody=new QWidget; auto* secureGrid=new QGridLayout(securityBody); secureGrid->setContentsMargins(0,0,0,0); secureGrid->setHorizontalSpacing(12); secureGrid->setVerticalSpacing(12);
        role=new QComboBox; role->addItems({"发送电脑","接收电脑"}); role->setCurrentIndex(readString(L"Role",L"Sender")==L"Receiver"?1:0); peer=new QLineEdit(QString::fromStdWString(readString(L"Peer"))); peer->setPlaceholderText("接收电脑的 IPv4 地址"); key=new QLineEdit(QString::fromStdWString(decryptKey(readString(L"Key")))); key->setEchoMode(QLineEdit::Password); key->setMaxLength(64);
        secureGrid->addWidget(field("用途",role),0,0); secureGrid->addWidget(field("对端 IPv4",peer),0,1,1,3); secureGrid->addWidget(field("共享密钥",key),1,0,1,2);
        auto* generate=new QPushButton("生成新密钥"); auto* copy=new QPushButton("复制密钥"); secureGrid->addWidget(generate,1,2,Qt::AlignBottom); secureGrid->addWidget(copy,1,3,Qt::AlignBottom); locked.insert(locked.end(),{role,peer,key,generate,copy});
        connect(generate,&QPushButton::clicked,this,[this]{ try { std::array<BYTE,32> bytes{}; if(BCryptGenRandom(nullptr,bytes.data(),ULONG(bytes.size()),BCRYPT_USE_SYSTEM_PREFERRED_RNG)!=0) throw std::runtime_error("Cannot generate key"); key->setText(QString::fromStdWString(hex(bytes.data(),bytes.size()))); SecureZeroMemory(bytes.data(),bytes.size()); append("新密钥尚未应用；请同步两台电脑并更新加密。"); } catch(const std::exception& e){ showError(e); } }); connect(copy,&QPushButton::clicked,this,[this]{ QApplication::clipboard()->setText(key->text()); });
        int column=0; for(const auto& item:std::array<std::pair<const char*,const char*>,4>{{{"配置 / 更新加密","Apply"},{"验证配置","Verify"},{"检查加密连接","Status"},{"移除本工具规则","Remove"}}}) { auto* button=new QPushButton(QString::fromUtf8(item.first)); secureGrid->addWidget(button,2,column++); locked.push_back(button); connect(button,&QPushButton::clicked,this,[this,action=std::string(item.second)]{ launch(action); }); }
        securityLayout->addWidget(securityBody); securityBody->setVisible(peer->text().isEmpty()); toggle->setIcon(chevronIcon(securityBody->isVisible())); toggle->setText(securityBody->isVisible()?"收起连接配置":"展开连接配置与共享密钥"); connect(toggle,&QPushButton::clicked,this,[this,toggle]{ securityBody->setVisible(!securityBody->isVisible()); toggle->setIcon(chevronIcon(securityBody->isVisible())); toggle->setText(securityBody->isVisible()?"收起连接配置":"展开连接配置与共享密钥"); });
        QVBoxLayout* logLayout=nullptr; root->addWidget(card(logLayout,"运行记录")); ageHint=label("捕获到发送：— · 不包含网络及接收端耗时","secondary"); ageHint->setWordWrap(true); logLayout->addWidget(ageHint); log=new QPlainTextEdit; log->setReadOnly(true); log->setMaximumBlockCount(240); log->setMinimumHeight(125); log->setMaximumHeight(175); logLayout->addWidget(log);
        root->addWidget(label("详细日志保存在 logs。切换模式前停止发送；FPS、区域与加密设置会沿用。","hint")); setBusy(false); append("已恢复原有设置。开始发送后切回游戏，保持相同场景进行对照测试。");
    }
    ~Window() override { SetEvent(stop); if(worker.joinable()) worker.join(); CloseHandle(stop); }
    void showError(const std::exception& e) { QMessageBox::warning(this,"NDI 发射器",QString::fromUtf8(e.what())); }
    void updateMode() {
        modeHint->setText(latest->isChecked()?"新帧准备好即发送；忙时只保留最新帧，不补发旧画面。FPS 为标称值，实际发送随输入变化。":"保留少量新帧平滑发送节奏；没有新帧时补发上一帧。新帧率与总发送率分别统计。"); fpsTitle->setText(latest->isChecked()?"标称 FPS":"输出 FPS");
        for(auto* metric:{sendValue,freshValue,repeatValue,waitValue}) if(metric) metric->setText("—");
        if(ageHint) ageHint->setText("捕获到发送：— · 不包含网络及接收端耗时");
    }
    void setBusy(bool value) { running=value; for(auto* control:locked) control->setEnabled(!value); stopButton->setEnabled(value); status->setText(value?"准备中…":"待机"); if(value) for(auto* metric:{sendValue,freshValue,repeatValue,waitValue}) metric->setText("—"); }
    void append(const QString& line) {
        log->appendPlainText(line); if(line.contains("Receiver connected")) status->setText("发送中"); if(line.contains("Waiting for receiver connection")) status->setText("等待接收端"); if(!line.contains(" send=")) return;
        auto number=[&](const QString& name){const auto m=QRegularExpression("(?:^|\\s)"+name+"=([0-9.]+)").match(line);return m.hasMatch()?m.captured(1):QString("—");};
        sendValue->setText(number("send")); freshValue->setText(number("fresh")); repeatValue->setText(number("repeat")); waitValue->setText(number("queue_wait_avg")); ageHint->setText("捕获到发送："+number("capture_to_send_avg")+" ms · 平均值，不包含网络及接收端耗时");
    }
    void post(const std::string& line) { QMetaObject::invokeMethod(this,[this,value=QString::fromUtf8(line.data(),int(line.size()))]{append(value);},Qt::QueuedConnection); }
    Options settings(bool diagnostic) const {
        Options opts; opts.name=name->text().toUtf8().toStdString(); opts.side=side->value(); opts.fps=fps->value(); opts.monitor=monitor->currentIndex(); opts.uyvy=format->currentIndex()==0; opts.latestFrame=latest->isChecked(); opts.captureOnly=diagnostic; opts.seconds=diagnostic?10:0;
        if(opts.monitor<0||(opts.side&&(opts.side<32||opts.side%2))) throw std::runtime_error("Choose a display and an even region size 32..4096 (or 0)");
        if(opts.name.empty()||opts.name.size()>200||opts.name.find_first_of("\\/:*?\"<>|\r\n")!=std::string::npos) throw std::runtime_error("Invalid source name"); return opts;
    }
    void save(bool requireEncryption) {
        const auto opts=settings(false); const auto addressText=this->peer->text().toStdWString(),plain=this->key->text().toStdWString();
        if(requireEncryption) { IN_ADDR address{}; if(InetPtonW(AF_INET,addressText.c_str(),&address)!=1) throw std::runtime_error("Enter the peer IPv4 address"); if(plain.size()!=64) throw std::runtime_error("Shared key requires 64 hexadecimal digits"); }
        HKEY registry=nullptr; if(RegCreateKeyExW(HKEY_CURRENT_USER,Registry,0,nullptr,0,KEY_SET_VALUE,nullptr,&registry,nullptr)!=ERROR_SUCCESS) throw std::runtime_error("Cannot open settings");
        struct Close { HKEY key; ~Close(){RegCloseKey(key);} } close{registry};
        writeString(registry,L"Name",wide(opts.name)); writeString(registry,L"Role",role->currentIndex()==1?L"Receiver":L"Sender"); writeString(registry,L"Peer",addressText);
        writeString(registry,L"SendMode",opts.latestFrame?L"Latest":L"Buffered"); writeString(registry,L"CaptureBackend",L"DXGI"); writeString(registry,L"CaptureFormat",opts.uyvy?L"UYVY":L"RGB");
        for(auto [setting,value] : {std::pair{L"Monitor",opts.monitor},{L"Size",opts.side},{L"Fps",opts.fps}}) { DWORD n=DWORD(value); if(RegSetValueExW(registry,setting,0,REG_DWORD,reinterpret_cast<BYTE*>(&n),sizeof(n))!=ERROR_SUCCESS) throw std::runtime_error("Cannot save settings"); }
        if(!plain.empty()) { auto bytes=unhex(plain); if(bytes.size()!=32) throw std::runtime_error("Shared key requires 64 hexadecimal digits");
            // Preserve the blob for an unchanged key: AppliedKey stays valid.
            const auto old=readString(L"Key"); if(decryptKey(old)!=hex(bytes.data(),bytes.size())) { DATA_BLOB input{DWORD(bytes.size()),bytes.data()},output{};
                if(!CryptProtectData(&input,L"Apotheosis NDI",nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&output)) throw std::runtime_error("Cannot protect key");
                const auto encrypted=hex(output.pbData,output.cbData); LocalFree(output.pbData); writeString(registry,L"Key",encrypted); } SecureZeroMemory(bytes.data(),bytes.size()); }
    }
    bool policy(const std::wstring& action,const std::wstring& address,const std::wstring& selectedRole) {
        const auto exe=executable(),script=exe.parent_path()/L"environment"/L"ndi-ipsec.ps1"; if(!std::filesystem::exists(script)) throw std::runtime_error("Missing environment/ndi-ipsec.ps1");
        wchar_t system[32768]{}; GetSystemDirectoryW(system,DWORD(std::size(system))); const auto powershell=std::filesystem::path(system)/L"WindowsPowerShell/v1.0/powershell.exe";
        std::wstring cmd=L"\""+powershell.wstring()+L"\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \""+script.wstring()+L"\" -Action "+action+L" -Peer "+address+L" -Role "+selectedRole+L" -SenderPath \""+exe.wstring()+L"\"";
        STARTUPINFOW startup{}; startup.cb=sizeof(startup); PROCESS_INFORMATION process{};
        if(!CreateProcessW(powershell.c_str(),cmd.data(),nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,&startup,&process)) throw std::runtime_error("Cannot run IPsec helper");
        CloseHandle(process.hThread); WaitForSingleObject(process.hProcess,INFINITE); DWORD code=1; GetExitCodeProcess(process.hProcess,&code); CloseHandle(process.hProcess);
        const auto suffix=action==L"Apply"?L"apply":action==L"Status"?L"status":action==L"Remove"?L"remove":L"verify";
        std::ifstream file(script.parent_path()/(L"ipsec-"+std::wstring(suffix)+L"-result.txt"),std::ios::binary); std::string value((std::istreambuf_iterator<char>(file)),{}); if(!value.empty()) post(value); return code==0;
    }

    void launch(const std::string& action) {
        if(running) return;
        try { const bool diagnostic=action=="Capture"; save(!diagnostic); const auto opts=settings(diagnostic); const auto address=peer->text().toStdWString(); const std::wstring selectedRole=role->currentIndex()==1?L"Receiver":L"Sender";
            if(action=="Send"&&selectedRole!=L"Sender") throw std::runtime_error("Select sender role to transmit video");
            if(worker.joinable()) worker.join(); ResetEvent(stop); setBusy(true); append(QString("开始：%1 · %2 FPS").arg(opts.latestFrame?"最新帧即发":"小缓存固定节拍").arg(opts.fps));
            worker=std::thread([this,action,opts,address,selectedRole]{ try { if(action!="Send"&&action!="Capture") policy(std::wstring(action.begin(),action.end()),address,selectedRole);
                    else if(opts.captureOnly||policy(L"Verify",address,selectedRole)) {if(!stopped(stop)){ timeBeginPeriod(1);struct Period{~Period(){timeEndPeriod(1);}} period;run(opts,stop,[this](const std::string& line){post(line);});}}
                } catch(const std::exception& e){post(e.what());} QMetaObject::invokeMethod(this,[this]{if(worker.joinable())worker.join();setBusy(false);append("任务已结束，可切换模式后再次开始。");},Qt::QueuedConnection); });
        } catch(const std::exception& e){setBusy(false);showError(e);}
    }
protected:
    void closeEvent(QCloseEvent* event) override {SetEvent(stop);if(worker.joinable())worker.join();event->accept();}
};
}
int ui(HINSTANCE,bool selfTest) {
    int argc=1;char appName[]="ndi_sender";char* argv[]={appName,nullptr};QApplication app(argc,argv);ApotheosisTheme::apply(app);QFile theme(":/style/theme.qss");if(!theme.open(QIODevice::ReadOnly))throw std::runtime_error("Cannot load Apotheosis theme");
    app.setStyleSheet(QString::fromUtf8(theme.readAll())+QStringLiteral("QScrollArea{background:transparent;border:none;}QPushButton#modeButton:checked{background:#302B20;border:1px solid #D5B56B;color:#E9CD8A;}QLabel#senderStatus{background:#222226;border:1px solid #35332D;border-radius:12px;padding:6px 14px;color:#D5B56B;}"));
    Window window(selfTest);if(!selfTest){window.show();return app.exec();}window.setAttribute(Qt::WA_DontShowOnScreen);window.show();app.processEvents();
    bool valid=window.start->isEnabled()&&!window.stopButton->isEnabled()&&window.format->count()==2&&window.key->echoMode()==QLineEdit::Password;
    const auto opts=window.settings(true);valid=valid&&opts.side==readInt(L"Size",416)&&opts.fps==readInt(L"Fps",240)&&opts.captureOnly&&opts.latestFrame==(readString(L"SendMode",L"Buffered")==L"Latest");
    const auto unchangedBlob=readString(L"Key");window.latest->click();valid=valid&&window.settings(false).latestFrame&&window.fpsTitle->text()=="标称 FPS";window.setBusy(true);valid=valid&&!window.latest->isEnabled()&&!window.buffered->isEnabled()&&window.stopButton->isEnabled();window.setBusy(false);window.buffered->click();valid=valid&&!window.settings(false).latestFrame;
    for(int i=0;i<300;++i)window.append(QString(600,'0'));window.append("capture=240.00fps send=240.00fps fresh=223.00fps repeat=17.00fps queue_wait_avg=3.05ms capture_to_send_avg=5.08ms LOG_RETENTION_OK");valid=valid&&window.log->toPlainText().contains("LOG_RETENTION_OK")&&window.log->document()->blockCount()<=240&&window.freshValue->text()=="223.00"&&window.waitValue->text()=="3.05"&&readString(L"Key")==unchangedBlob;
    std::array<BYTE,32> secret{};for(size_t i=0;i<secret.size();++i)secret[i]=BYTE(i);DATA_BLOB input{DWORD(secret.size()),secret.data()},encrypted{};valid=valid&&CryptProtectData(&input,L"NDI self-test",nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&encrypted);if(encrypted.pbData){valid=valid&&decryptKey(hex(encrypted.pbData,encrypted.cbData))==hex(secret.data(),secret.size());LocalFree(encrypted.pbData);}
    const auto snapshots=qEnvironmentVariable("NDI_UI_SNAPSHOT_DIR");if(!snapshots.isEmpty()){
        QDir().mkpath(snapshots);window.log->clear();window.peer->setText("192.0.2.10");window.key->setText(QString(64,'0'));window.name->setText("Apotheosis");window.append("对照测试 · 小缓存 / 最新帧\n等待接收端连接，开始后切回游戏。");
        window.buffered->click();window.securityBody->hide();app.processEvents();valid=valid&&window.grab().save(snapshots+"/buffered.png");
        window.latest->click();app.processEvents();valid=valid&&window.grab().save(snapshots+"/latest.png");
        window.resize(940,1000);window.securityBody->show();if(auto* tb=window.findChild<QPushButton*>("securityToggle")){tb->setIcon(chevronIcon(true));tb->setText("收起连接配置");}app.processEvents();
        for(auto* control:window.locked) if(control->isVisible()) valid=valid&&control->parentWidget()->rect().contains(control->geometry());
        valid=valid&&window.grab().save(snapshots+"/encryption.png");
    }
    window.close();return valid?0:1;
}
}
