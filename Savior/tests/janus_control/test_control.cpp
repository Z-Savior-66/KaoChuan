// QCoreApplication only: never creates a window, opens a port or injects real input.
#include "hardware/HardwareActions.h"
#include "hardware/JanusActions.h"
#include "hardware/JanusModeHotkey.h"
#include "keyboard/hotkey_selection.h"
#include "config/ConfigManager.h"
#include "config.h"
#include "mouse/janus_settings.h"
#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimer>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

static int checks=0, failures=0;
#define CHECK(expr) do{++checks;if(!(expr)){++failures;std::printf("FAIL line %d: %s\n",__LINE__,#expr);}}while(0)

class Board : public janus::ITransport {
public:
    std::shared_ptr<std::vector<uint8_t>> trace;
    std::atomic<int> reject{-1}, silent{-1};
    std::atomic<bool> wrongMode{false};
    std::atomic<unsigned> apiVersion{4};
    bool ignoreNetwork=false,dropNetworkAck=false,wrongNetworkEcho=false;
    janus::NetworkConfig network{{192,168,7,2},{192,168,7,1},{255,255,255,0},17890,3};
    uint8_t mode=0, pass=0, rate=3;
    bool usbEnum=true;
    unsigned enumPolls=0,enumReadyAfter=0;
    janus::GamepadConfig gamepad=janus::defaultGamepad();
    std::vector<uint8_t> commands;
    int send(const uint8_t* data,size_t len) override {
        janus::Parser parser; janus::Frame frame;parser.feed(data,len);
        if(!parser.pop(frame))return -1;
        std::lock_guard<std::mutex> lock(mutex);
        commands.push_back(frame.cmd);
        if(trace)trace->push_back(frame.cmd);
        if(frame.cmd==silent.load())return static_cast<int>(len);
        const uint8_t seq=frame.seq & janus::kSeqMask;
        std::vector<uint8_t> payload{seq};uint8_t reply=janus::kRespAck;
        if(frame.cmd==reject.load()){reply=janus::kRespNak;payload.push_back(2);}
        else {
            if(frame.cmd==janus::kCmdSetMode)mode=frame.payload[0];
            if(frame.cmd==janus::kCmdSetPassMode)pass=frame.payload[0];
            if(frame.cmd==janus::kCmdSetRate)rate=frame.payload[0];
            if(frame.cmd==janus::kCmdSetGamepad && (!gp_decode(frame.payload.data(),static_cast<uint16_t>(frame.payload.size()),gamepad.data()) || (frame.payload.size()==GP_WIRE_BYTES && apiVersion<9))){reply=janus::kRespNak;payload.push_back(2);}
            if(frame.cmd==janus::kCmdSetGamepadResponse && !gp_response_set(gamepad.data(),1,frame.payload.data())){reply=janus::kRespNak;payload.push_back(2);}
            if(frame.cmd==janus::kCmdSetGamepadControls){if(frame.payload.size()!=GP_CONTROLS_BYTES||!gp_controls_valid(frame.payload.data())){reply=janus::kRespNak;payload.push_back(2);}else std::copy_n(frame.payload.begin(),GP_CONTROLS_BYTES,gamepad.begin()+GP_CONTROLS);}
            if(frame.cmd==janus::kCmdSetGamepadDelays){if(frame.payload.size()!=GP_SWAP_DELAY_BYTES||!gp_switch_delays_valid(frame.payload.data())){reply=janus::kRespNak;payload.push_back(2);}else std::copy_n(frame.payload.begin(),GP_SWAP_DELAY_BYTES,gamepad.begin()+GP_SWAP_DELAY);}
            if(frame.cmd==janus::kCmdSetGamepadDelay){if(frame.payload.size()!=2 || (frame.payload[0]|(unsigned(frame.payload[1])<<8))>5000){reply=janus::kRespNak;payload.push_back(2);}else for(unsigned i=0;i<GP_SWAP_DELAY_COUNT;i++)std::copy_n(frame.payload.begin(),2,gamepad.begin()+GP_SWAP_DELAY+2*i);}
            if(frame.cmd==janus::kCmdSetGamepadInputs){if(!gp_input_extension_valid(frame.payload.data())){reply=janus::kRespNak;payload.push_back(2);}else std::copy_n(frame.payload.begin(),GP_INPUT_EXTENSION_BYTES,gamepad.begin()+GP_SWITCH_INPUTS);}
            if(frame.cmd==janus::kCmdSetNet) {
                if(!ignoreNetwork) {
                    std::copy_n(frame.payload.begin(),4,network.ip.begin());
                    std::copy_n(frame.payload.begin()+4,4,network.gateway.begin());
                    std::copy_n(frame.payload.begin()+8,4,network.mask.begin());
                    network.port=static_cast<uint16_t>(frame.payload[12]|(frame.payload[13]<<8));
                }
                if(dropNetworkAck)return static_cast<int>(len);
            }
            if(frame.cmd==janus::kCmdGetVersion){
                reply=janus::kRespVersion;
                payload={0x15,1,0x9a,0x24,0x2f,0x5c,0xff,1,0,0,pass,seq};
            }else if(frame.cmd==janus::kCmdGetApiVersion){
                reply=janus::kRespApiVersion;payload={static_cast<uint8_t>(apiVersion.load()),0,static_cast<uint8_t>(wrongMode ? 1-mode : mode),seq};
            }else if(frame.cmd==janus::kCmdGetNetwork) {
                reply=janus::kRespNetwork;payload={1};
                payload.insert(payload.end(),network.ip.begin(),network.ip.end());
                payload.insert(payload.end(),network.gateway.begin(),network.gateway.end());
                payload.insert(payload.end(),network.mask.begin(),network.mask.end());
                payload.push_back(network.port&255);payload.push_back(network.port>>8);
                payload.push_back(network.flags);payload.push_back(wrongNetworkEcho ? ((seq+1)&127) : seq);
            }else if(frame.cmd==janus::kCmdGetGamepad){
                reply=janus::kRespGamepad;uint8_t wire[GP_WIRE_BYTES];const auto n=gp_encode(gamepad.data(),wire,apiVersion>=9 && !frame.payload.empty());payload.assign(wire,wire+n);payload.push_back(seq);
            }else if(frame.cmd==janus::kCmdGetGamepadResponse){reply=janus::kRespGamepadResponse;payload.assign(gamepad.begin()+GP_SWITCHED_RESPONSE,gamepad.begin()+GP_SWITCH_INPUTS);payload.push_back(seq);
            }else if(frame.cmd==janus::kCmdGetGamepadControls){reply=janus::kRespGamepadControls;payload.assign(gamepad.begin()+GP_CONTROLS,gamepad.end());payload.push_back(seq);
            }else if(frame.cmd==janus::kCmdGetGamepadDelays){reply=janus::kRespGamepadDelays;payload.assign(gamepad.begin()+GP_SWAP_DELAY,gamepad.begin()+GP_DELAY_CONFIG_BYTES);payload.push_back(seq);
            }else if(frame.cmd==janus::kCmdGetGamepadDelay){reply=janus::kRespGamepadDelay;payload.assign(gamepad.begin()+GP_SWAP_DELAY,gamepad.begin()+GP_SWAP_DELAY+2);payload.push_back(seq);
            }else if(frame.cmd==janus::kCmdGetGamepadInputs){reply=janus::kRespGamepadInputs;payload.assign(gamepad.begin()+GP_SWITCH_INPUTS,gamepad.begin()+GP_INPUT_CONFIG_BYTES);payload.push_back(seq);
            }else if(frame.cmd==janus::kCmdGetStats){
                reply=janus::kRespStats;janus::Stats stats{};stats.fwVer=0x120;stats.passMode=pass;stats.rate=rate;stats.usbEnum=usbEnum || (enumReadyAfter && ++enumPolls>=enumReadyAfter);stats.hostDevs=3;
                payload.resize(sizeof(stats)+1);std::memcpy(payload.data(),&stats,sizeof(stats));payload.back()=seq;
            }
        }
        if(frame.ackRequested()){
            const auto bytes=janus::buildFrame(reply,seq,false,payload);
            rx.insert(rx.end(),bytes.begin(),bytes.end());cv.notify_one();
        }
        return static_cast<int>(len);
    }
    int recv(uint8_t* out,size_t capacity) override {
        std::unique_lock<std::mutex> lock(mutex);
        cv.wait_for(lock,std::chrono::milliseconds(5),[&]{return !rx.empty();});
        const size_t count=std::min(capacity,rx.size());
        for(size_t i=0;i<count;++i){out[i]=rx.front();rx.pop_front();}
        return static_cast<int>(count);
    }
    bool ok() const override{return true;}
    const char* name() const override{return "memory board";}
    const std::string& lastError() const override {static const std::string none;return none;}
    void setRecvTimeout(int) override{}
    void clear(){std::lock_guard<std::mutex> lock(mutex);commands.clear();}
    int count(uint8_t cmd){std::lock_guard<std::mutex> lock(mutex);return static_cast<int>(std::count(commands.begin(),commands.end(),cmd));}
    void physicalGamepad(const std::vector<uint8_t>& payload){auto f=janus::buildFrame(janus::kAsyncGamepad,0,false,payload);std::lock_guard lock(mutex);rx.insert(rx.end(),f.begin(),f.end());cv.notify_one();}
    void physical(uint8_t mouse,uint8_t mod,std::initializer_list<uint8_t> keys){
        std::vector<uint8_t> keyboard(7);keyboard[0]=mod;std::copy(keys.begin(),keys.end(),keyboard.begin()+1);
        auto a=janus::buildFrame(janus::kAsyncButton,0,false,std::vector<uint8_t>{mouse,0});
        auto b=janus::buildFrame(janus::kAsyncKey,0,false,keyboard);
        std::lock_guard<std::mutex> lock(mutex);rx.insert(rx.end(),a.begin(),a.end());rx.insert(rx.end(),b.begin(),b.end());cv.notify_one();
    }
    void event(uint8_t code,uint8_t state){auto bytes=janus::buildFrame(janus::kAsyncEvent,0,false,std::vector<uint8_t>{code,state});std::lock_guard<std::mutex> lock(mutex);rx.insert(rx.end(),bytes.begin(),bytes.end());cv.notify_one();}
private:
    std::mutex mutex;std::condition_variable cv;std::deque<uint8_t> rx;
};

static void configTests(const QString& dir){
    Config defaults;CHECK(defaults.janus_transport=="serial");CHECK(defaults.janus_apply_on_connect==0);
    const auto file=dir+QStringLiteral("/profile.ini");
    defaults.janus_transport="serial";defaults.janus_ip="192.168.7.2";defaults.janus_port="COM13";defaults.janus_mode=1;
    defaults.janus_mode_hotkey=0x41;defaults.janus_pause_aim_when_swapped=true;
    CHECK(defaults.saveConfig(file.toStdString()));
    Config loaded;CHECK(loaded.loadConfig(file.toStdString()));
    CHECK(loaded.janus_transport=="serial");CHECK(loaded.janus_ip=="192.168.7.2");CHECK(loaded.janus_port=="COM13");CHECK(loaded.janus_mode==1);
    CHECK(loaded.janus_mode_hotkey==0x41);CHECK(loaded.janus_pause_aim_when_swapped);
    auto legacy=[&](const QByteArray& content){QFile f(file);CHECK(f.open(QIODevice::WriteOnly));f.write(content);f.close();CHECK(loaded.loadConfig(file.toStdString()));};
    legacy("janus_ip = 192.168.7.2\n");CHECK(loaded.janus_transport=="udp");
    legacy("janus_ip =\njanus_port = COM13\n");CHECK(loaded.janus_transport=="serial");
    legacy("janus_transport = serial\njanus_ip = 192.168.7.2\n");CHECK(loaded.janus_transport=="serial");
    legacy("janus_transport = udp\njanus_ip = 192.168.7.2\n");CHECK(loaded.janus_transport=="udp");
    auto& cm=ConfigManager::instance();cm.load(file);
    cm.setJanusTransport("serial");cm.setJanusIp("192.168.7.2");cm.setJanusPort("COM13");cm.setJanusMode(1);
    CHECK(cm.janusTransport()=="serial");CHECK(cm.janusMode()==1);
    cm.setJanusTransport("udp");CHECK(cm.janusTransport()=="udp");CHECK(cm.janusPort()=="COM13");
    cm.setJanusTransport("serial");CHECK(cm.janusIp()=="192.168.7.2");
    const auto oldProfile=dir+QStringLiteral("/legacy.ini");
    {QFile f(oldProfile);CHECK(f.open(QIODevice::WriteOnly));f.write("janus_ip = 192.168.7.2\n");}
    {QSettings oldCache(oldProfile+".cache",QSettings::IniFormat);oldCache.setValue("Hardware/janus_ip","192.168.7.2");oldCache.sync();}
    cm.load(oldProfile);CHECK(cm.janusTransport()=="udp");
    CHECK(!cm.janusApplyOnConnect());
    cm.setJanusIp("");CHECK(cm.janusTransport()=="udp");
    cm.setJanusTransport("serial");cm.setJanusIp("192.168.7.2");CHECK(cm.janusTransport()=="serial");
    std::puts("PASS: explicit transport, endpoint retention, profile save/reload and legacy migration");
}

static void commandTests(){
    auto owned=std::make_unique<Board>();auto* board=owned.get();
    auto connection=std::make_unique<janus::JanusConnection>(std::move(owned));
    mouse_driver::JanusDriver driver(std::move(connection),false);
    mouse_driver::JanusBoardSettings settings;settings.mode=1;
    auto result=performJanusOperation(driver,settings,1);CHECK(result.ok);
    CHECK(board->count(janus::kCmdSaveConfig)==0);
    CHECK(result.boardState.contains(QStringLiteral("249a:5c2f")));
    CHECK(result.boardState.contains(QString::fromUtf8(u8"上报节奏：跟随原设备")));
    result=performJanusOperation(driver,settings,2);CHECK(result.ok);CHECK(board->count(janus::kCmdSaveConfig)==1);
    const uint8_t stages[]={janus::kCmdSetMode,janus::kCmdSetPassMode,janus::kCmdSetRate,janus::kCmdSetSmooth,
        janus::kCmdSetTimeout,janus::kCmdSetKbdHold,janus::kCmdSetIdentity};
    for(auto stage:stages){
        board->clear();board->reject=stage;
        result=performJanusOperation(driver,settings,2);CHECK(!result.ok);
        CHECK(board->count(janus::kCmdSaveConfig)==0);
        CHECK(board->commands.back()==stage);
    }
    board->reject=-1;board->wrongMode=true;board->clear();
    result=performJanusOperation(driver,settings,2);CHECK(!result.ok);CHECK(board->count(janus::kCmdSaveConfig)==0);CHECK(!result.boardState.isEmpty());
    board->wrongMode=false;board->reject=janus::kCmdSaveConfig;
    result=performJanusOperation(driver,settings,2);CHECK(!result.ok);
    board->reject=janus::kCmdPanic;result=performJanusOperation(driver,settings,3);CHECK(!result.ok);
    board->reject=-1;board->silent=janus::kCmdSetMode;board->clear();
    HardwareActions actions;QEventLoop loop;QTimer heartbeat;heartbeat.setInterval(5);int ticks=0;bool done=false,ok=true;
    QObject::connect(&heartbeat,&QTimer::timeout,[&]{++ticks;});heartbeat.start();
    QObject::connect(&actions,&HardwareActions::finished,[&](const QString&,bool success,const QString&){ok=success;done=true;loop.quit();});
    const auto begin=std::chrono::steady_clock::now();
    CHECK(actions.run("apply/save timeout",[&]{return performJanusOperation(driver,settings,2);}));
    const auto launch=std::chrono::steady_clock::now()-begin;
    CHECK(launch<std::chrono::milliseconds(150));CHECK(actions.busy());
    CHECK(!actions.run("overlap",[]{return HardwareActions::Result{true,{}};}));
    QTimer::singleShot(3000,&loop,&QEventLoop::quit);loop.exec();heartbeat.stop();
    CHECK(done);CHECK(!ok);CHECK(ticks>=10);CHECK(!actions.busy());CHECK(board->count(janus::kCmdSaveConfig)==0);
    std::printf("PASS: actual timeout job returned immediately; event loop handled %d heartbeats while waiting\n",ticks);
    done=false;CHECK(actions.run("exception",[]{throw std::runtime_error("test failure");return HardwareActions::Result{};}));
    QTimer::singleShot(1000,&loop,&QEventLoop::quit);loop.exec();CHECK(done);CHECK(!ok);CHECK(!actions.busy());
    std::puts("PASS: every setting ACK/NAK, partial failure blocks Flash, readback mismatch blocks Flash, exceptions recover");
}

static void connectionTests(){
    {
        auto board=std::make_unique<Board>();auto trace=std::make_shared<std::vector<uint8_t>>();board->trace=trace;
        auto conn=std::make_unique<janus::JanusConnection>(std::move(board));
        auto driver=mouse_driver::JanusDriver::openVerified(std::move(conn),true);
        CHECK(driver->isOpen());CHECK(driver->lastError().empty());CHECK(trace->front()==janus::kCmdGetVersion);
        CHECK(trace->size()==2);CHECK(trace->back()==janus::kCmdSubAsync);
    }
    {
        auto board=std::make_unique<Board>();auto trace=std::make_shared<std::vector<uint8_t>>();board->trace=trace;board->silent=janus::kCmdGetVersion;
        auto conn=std::make_unique<janus::JanusConnection>(std::move(board));
        auto driver=mouse_driver::JanusDriver::openVerified(std::move(conn),true);
        CHECK(!driver->isOpen());CHECK(!driver->lastError().empty());CHECK(trace->size()==1);
        CHECK(trace->front()==janus::kCmdGetVersion);driver.reset();CHECK(trace->size()==1);
    }
    {
        auto board=std::make_unique<Board>();auto trace=std::make_shared<std::vector<uint8_t>>();board->trace=trace;board->reject=janus::kCmdSubAsync;
        auto conn=std::make_unique<janus::JanusConnection>(std::move(board));
        auto driver=mouse_driver::JanusDriver::openVerified(std::move(conn),false);
        CHECK(!driver->isOpen());CHECK(trace->size()==2);driver.reset();CHECK(trace->size()==2);
    }
    for(unsigned mode=0;mode<4;mode++)CHECK(mouse_driver::janusManualInputMode(
        mouse_driver::janusAllowsManualMouse(mode),mouse_driver::janusAllowsManualKeyboard(mode))==mode);
    CHECK(mouse_driver::janusManualInputMode(true,true)==0);
    CHECK(mouse_driver::janusManualInputMode(false,true)==1);
    CHECK(mouse_driver::janusManualInputMode(true,false)==2);
    CHECK(mouse_driver::janusManualInputMode(false,false)==3);
    std::puts("PASS: unreachable endpoint stays disconnected; no subscription, settings or cleanup input is sent before verification; manual input mapping unchanged");
}

static void networkTests(){
    janus::NetworkConfig desired;QString error;
    CHECK(parseJanusNetworkFields("192.168.31.200","192.168.31.1","255.255.255.0",17891,desired,error));
    CHECK(janusIpv4Text(desired.ip)==QStringLiteral("192.168.31.200"));
    const auto valid=desired;
    struct Invalid {const char* ip;const char* gw;const char* mask;int port;};
    const Invalid invalid[]={
        {"127.0.0.1","0.0.0.0","255.255.255.0",17890},
        {"224.0.0.2","0.0.0.0","255.255.255.0",17890},
        {"0.1.2.3","0.0.0.0","255.255.255.0",17890},
        {"192.168.31.0","192.168.31.1","255.255.255.0",17890},
        {"192.168.31.255","192.168.31.1","255.255.255.0",17890},
        {"192.168.31.2","192.168.7.1","255.255.255.0",17890},
        {"192.168.31.2","192.168.31.2","255.255.255.0",17890},
        {"192.168.31.2","0.0.0.0","255.0.255.0",17890},
        {"192.168.31.2","0.0.0.0","0.0.0.0",17890},
        {"192.168.31.2","0.0.0.0","255.255.255.255",17890},
        {"192.168.31.2","0.0.0.0","255.255.255.0",0},
        {"192.168.31.2","0.0.0.0","255.255.255.0",65536},
        {"192.168.31","0.0.0.0","255.255.255.0",17890},
        {"192.168.31.256","0.0.0.0","255.255.255.0",17890}};
    for(const auto& v:invalid)CHECK(!parseJanusNetworkFields(v.ip,v.gw,v.mask,v.port,desired,error));
    CHECK(parseJanusNetworkFields("192.168.31.200","0.0.0.0","255.255.255.0",1,desired,error));
    desired=valid;
    auto make=[](Board*& board,bool udp){
        auto owned=std::make_unique<Board>();board=owned.get();
        return std::make_unique<mouse_driver::JanusDriver>(std::make_unique<janus::JanusConnection>(std::move(owned)),udp);
    };
    {
        Board* board;auto driver=make(board,false);board->clear();
        auto result=performJanusNetworkOperation(*driver,desired,0);
        CHECK(result.ok && result.network);CHECK(board->count(janus::kCmdSetNet)==0);CHECK(board->count(janus::kCmdSaveConfig)==0);
        result=performJanusNetworkOperation(*driver,desired,2);
        CHECK(result.ok && result.network);CHECK(janus::sameNetworkConfig(*result.network,desired));
        CHECK(board->count(janus::kCmdSetNet)==1);CHECK(board->count(janus::kCmdSaveConfig)==1);CHECK(driver->isOpen());
        board->clear();result=performJanusNetworkOperation(*driver,desired,1);
        CHECK(result.ok);CHECK(board->count(janus::kCmdSetNet)==0);
    }
    {
        Board* board;auto driver=make(board,false);board->apiVersion=3;board->clear();
        const auto result=performJanusNetworkOperation(*driver,desired,2);CHECK(!result.ok);
        CHECK(board->count(janus::kCmdGetNetwork)==0);CHECK(board->count(janus::kCmdSetNet)==0);CHECK(board->count(janus::kCmdSaveConfig)==0);
    }
    {
        Board* board;auto driver=make(board,false);board->wrongNetworkEcho=true;
        janus::NetworkConfig readback;CHECK(!driver->queryNetwork(readback,20));
        board->wrongNetworkEcho=false;CHECK(driver->queryNetwork(readback,100));
        board->reject=janus::kCmdSaveConfig;
        const auto result=performJanusNetworkOperation(*driver,desired,2);
        CHECK(!result.ok && result.network);CHECK(board->count(janus::kCmdSaveConfig)==1);
    }
    {
        Board* board;auto driver=make(board,false);board->reject=janus::kCmdSetNet;board->clear();
        auto result=performJanusNetworkOperation(*driver,desired,2);CHECK(!result.ok);CHECK(board->count(janus::kCmdSaveConfig)==0);
        board->reject=-1;board->ignoreNetwork=true;
        result=performJanusNetworkOperation(*driver,desired,2);CHECK(!result.ok);CHECK(board->count(janus::kCmdSaveConfig)==0);
    }
    {
        Board* board;auto driver=make(board,false);board->network.flags=0;board->clear();
        const auto result=performJanusNetworkOperation(*driver,desired,2);CHECK(!result.ok);CHECK(result.network.has_value());CHECK(board->count(janus::kCmdSaveConfig)==0);
    }
    {
        Board* board;auto driver=make(board,false);board->network.flags=1; // Valid stack, cable may be unplugged during serial provisioning.
        const auto result=performJanusNetworkOperation(*driver,desired,2);CHECK(result.ok);CHECK(board->count(janus::kCmdSaveConfig)==1);
    }
    for(bool lostAck:{false,true}) {
        Board* old;auto driver=make(old,true);old->dropNetworkAck=lostAck;old->clear();
        auto trace=std::make_shared<std::vector<uint8_t>>();int probes=0;
        auto probe=[&](const janus::NetworkConfig& config){
            ++probes;CHECK(janus::sameNetworkConfig(config,desired));
            auto board=std::make_unique<Board>();board->network=config;board->network.flags=3;board->trace=trace;
            return std::make_unique<janus::JanusConnection>(std::move(board));
        };
        const auto result=performJanusNetworkOperation(*driver,desired,2,probe);
        CHECK(result.ok && result.network && result.reconnectRequired);CHECK(!driver->isOpen());CHECK(probes==1);
        CHECK(old->count(janus::kCmdSaveConfig)==0);CHECK(std::count(trace->begin(),trace->end(),janus::kCmdSaveConfig)==1);
    }
    {
        Board* board;auto driver=make(board,true);board->clear();
        const auto result=performJanusNetworkOperation(*driver,desired,2,[](const janus::NetworkConfig&){return std::unique_ptr<janus::JanusConnection>{};});
        CHECK(!result.ok && result.reconnectRequired && !result.network);CHECK(!driver->isOpen());CHECK(board->count(janus::kCmdSaveConfig)==0);
    }
    std::puts("PASS: network read/validation/serial apply, old API gate, stack failure, missing cable, UDP handoff/lost ACK and no save before verified new address");
}

static void delayTests(){
    auto owned=std::make_unique<Board>();auto* board=owned.get();board->apiVersion=11;
    mouse_driver::JanusDriver driver(std::make_unique<janus::JanusConnection>(std::move(owned)),false);auto c=janus::defaultGamepad();for(unsigned i=0;i<GP_SWAP_DELAY_COUNT;i++)c[GP_SWAP_DELAY+2*i]=200;
    board->clear();CHECK(!driver.setGamepad(c));CHECK(board->count(janus::kCmdSetGamepad)==0);
    board->apiVersion=12;CHECK(driver.setGamepad(c));janus::GamepadConfig read;CHECK(driver.queryGamepad(read));CHECK(read==c);
    board->reject=janus::kCmdSetGamepadDelay;CHECK(!driver.setGamepad(c));board->reject=-1;
    for(unsigned i=0;i<GP_SWAP_DELAY_COUNT;i++)c[GP_SWAP_DELAY+2*i]=0;CHECK(driver.setGamepad(c));CHECK(driver.queryGamepad(read));CHECK(read==c);
    puts("PASS API12 delay roundtrip, zero reset, API11 pre-write rejection and failed delay write");
}
static void perKeyDelayTests(){
    auto owned=std::make_unique<Board>();auto* board=owned.get();board->apiVersion=12;
    mouse_driver::JanusDriver driver(std::make_unique<janus::JanusConnection>(std::move(owned)),false);
    auto c=janus::defaultGamepad();for(unsigned i=0;i<GP_SWAP_DELAY_COUNT;i++){c[GP_SWAP_DELAY+2*i]=uint8_t(i*177);c[GP_SWAP_DELAY+2*i+1]=uint8_t((i*177)>>8);}
    CHECK(gp_required_api(c.data())==13);board->clear();CHECK(!driver.setGamepad(c));CHECK(board->count(janus::kCmdSetGamepad)==0);
    board->apiVersion=13;CHECK(driver.setGamepad(c));janus::GamepadConfig read;CHECK(driver.queryGamepad(read));CHECK(read==c);
    board->reject=janus::kCmdSetGamepadDelays;CHECK(!driver.setGamepad(c));board->reject=-1;
    board->silent=janus::kCmdGetGamepadDelays;CHECK(!driver.queryGamepad(read));board->silent=-1;
    puts("PASS API13 eight distinct delays roundtrip, API12 pre-write rejection and send/read failures");
}
static void controlExtensionTests(){
    auto owned=std::make_unique<Board>();auto* board=owned.get();board->apiVersion=13;
    mouse_driver::JanusDriver driver(std::make_unique<janus::JanusConnection>(std::move(owned)),false);
    auto c=janus::defaultGamepad();c[GP_X_SECOND]=0x06;c[GP_X_THIRD]=GP_INPUT_MOUSE_LEFT+3;c[GP_FORCE_NORMAL]=0x1e;c[GP_FORCE_SWAPPED]=0x1f;
    CHECK(gp_required_api(c.data())==14);board->clear();CHECK(!driver.setGamepad(c));CHECK(board->count(janus::kCmdSetGamepad)==0);
    board->apiVersion=14;CHECK(driver.setGamepad(c));janus::GamepadConfig read;CHECK(driver.queryGamepad(read));CHECK(read==c);
    board->reject=janus::kCmdSetGamepadControls;CHECK(!driver.setGamepad(c));board->reject=-1;
    board->silent=janus::kCmdGetGamepadControls;CHECK(!driver.queryGamepad(read));board->silent=-1;
    c[GP_X_SECOND]=c[GP_X_THIRD]=c[GP_FORCE_NORMAL]=c[GP_FORCE_SWAPPED]=0;CHECK(driver.setGamepad(c));CHECK(driver.queryGamepad(read));CHECK(read==c);
    puts("PASS API14 X extra sources/forced layouts roundtrip, reset, old API pre-write rejection and send/read failures");
}
static void api11Tests(){
    auto owned=std::make_unique<Board>();auto* board=owned.get();board->apiVersion=10;
    mouse_driver::JanusDriver driver(std::make_unique<janus::JanusConnection>(std::move(owned)),false);
    auto config=janus::defaultGamepad();config[GP_SWITCH_INPUTS]=0x35;config[GP_SWITCH_INPUTS+1]=GP_INPUT_MOUSE_LEFT+3;config[GP_REAL_INPUT_POLICY]=1;
    board->clear();CHECK(!driver.setGamepad(config));CHECK(board->count(janus::kCmdSetGamepad)==0);
    board->apiVersion=11;CHECK(driver.setGamepad(config));janus::GamepadConfig returned;CHECK(driver.queryGamepad(returned));CHECK(returned==config);
    board->reject=janus::kCmdSetGamepadInputs;CHECK(!driver.setGamepad(config));board->reject=-1;
    CHECK(driver.connection()->realGamepadPressed(12)==-1);board->physicalGamepad({0x80,0x10,128,0});
    for(unsigned i=0;i<100&&driver.connection()->realGamepadPressed(12)!=1;i++)std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK(driver.connection()->realGamepadPressed(7)==1&&driver.connection()->realGamepadPressed(12)==1&&driver.connection()->realGamepadPressed(16)==1&&driver.connection()->realGamepadPressed(17)==0);
    board->event(janus::kEvtLinkDown,0);for(unsigned i=0;i<100&&driver.connection()->realGamepadPressed(12)!=-1;i++)std::this_thread::sleep_for(std::chrono::milliseconds(2));CHECK(driver.connection()->realGamepadPressed(12)==-1);
    puts("PASS: API11 complete role profile, old API rejection before writes, failed extension and physical gamepad hotkey cache/invalidation");
}
static void gamepadTests(){
    auto owned=std::make_unique<Board>();auto* board=owned.get();board->apiVersion=7;
    mouse_driver::JanusDriver driver(std::make_unique<janus::JanusConnection>(std::move(owned)),false);
    mouse_driver::JanusBoardSettings settings;settings.mode=janus::kModeGamepad;settings.gamepad=janus::defaultGamepad();
    board->clear();auto legacy=performJanusOperation(driver,settings,2);CHECK(!legacy.ok);CHECK(legacy.message.contains(QStringLiteral("API 9")));CHECK(board->count(janus::kCmdSetGamepad)==0);CHECK(board->count(janus::kCmdSaveConfig)==0);board->apiVersion=8;settings.gamepad[GP_MOUSE_SMOOTH]=0;gp_response_get(settings.gamepad.data(),0,settings.gamepad.data()+GP_SWITCHED_RESPONSE);
    board->clear();board->usbEnum=false;
    auto result=performJanusOperation(driver,settings,2);
    CHECK(!result.ok);CHECK(result.message.contains(QStringLiteral("USB")));CHECK(board->count(janus::kCmdSaveConfig)==0);
    CHECK(board->count(janus::kCmdSetGamepad)==1);CHECK(!result.boardState.isEmpty());
    board->clear();board->enumReadyAfter=3;board->enumPolls=0;
    result=performJanusOperation(driver,settings,2);
    CHECK(result.ok);CHECK(board->count(janus::kCmdSaveConfig)==1);CHECK(board->enumPolls>=3);
    board->usbEnum=false;board->enumReadyAfter=0;
    result=performJanusOperation(driver,settings,0);CHECK(!result.ok);CHECK(result.message.contains(QStringLiteral("43")));
    board->usbEnum=true;settings.gamepad[GP_SWAP_KEY]=0x41;
    board->physical(2,2,{0x1a,0x41});
    for(unsigned i=0;i<100 && driver.physicalKeyPressed(0x41)!=1;i++)std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK(driver.physicalButtonPressed(2)==1);CHECK(driver.physicalButtonPressed(1)==0);CHECK(driver.physicalKeyPressed(0x1a)==1);CHECK(driver.physicalKeyPressed(0xe1)==1);
    result=performJanusOperation(driver,settings,1);CHECK(result.ok);
    CHECK(driver.physicalButtonPressed(2)==1);CHECK(driver.physicalKeyPressed(0x1a)==1);CHECK(driver.physicalKeyPressed(0x41)==1);
    board->physical(0,0,{});for(unsigned i=0;i<100 && driver.physicalKeyPressed(0x41)!=0;i++)std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK(driver.physicalButtonPressed(2)==0);CHECK(driver.physicalKeyPressed(0x1a)==0);
    std::puts("PASS: gamepad profile and toggle key preserve raw mouse/keyboard/modifier hotkey snapshots; releases remain physical");
    std::puts("PASS: gamepad missing USB enumeration blocks Flash, delayed enumeration succeeds, disconnected status is not success");
    settings.gamepad[gp_second_offset(12)]=0x09;board->clear();
    result=performJanusOperation(driver,settings,2);CHECK(!result.ok && result.message.contains(QStringLiteral("API 9")));CHECK(board->count(janus::kCmdSetGamepad)==0 && board->count(janus::kCmdSetMode)==0 && board->count(janus::kCmdSaveConfig)==0);
    board->apiVersion=9;gp_set_parameter(settings.gamepad.data(),GP_GAIN_LO,409600);gp_set_parameter(settings.gamepad.data(),GP_ADS_LO,409600);settings.gamepad[GP_DEADZONE]=100;gp_set_parameter(settings.gamepad.data(),GP_RETURN_MS,2000);
    settings.gamepad[GP_LEFT_LIMIT]=55;settings.gamepad[GP_RIGHT_LIMIT]=88;settings.gamepad[GP_RANDOM_ENABLED]=1;settings.gamepad[GP_RANDOM_MIN]=65;settings.gamepad[GP_RANDOM_MAX]=75;settings.gamepad[GP_MOUSE_SMOOTH]=8;gp_response_get(settings.gamepad.data(),0,settings.gamepad.data()+GP_SWITCHED_RESPONSE);
    board->clear();result=performJanusOperation(driver,settings,2);CHECK(result.ok);CHECK(board->gamepad==settings.gamepad);CHECK(board->count(janus::kCmdSetGamepad)==1 && board->count(janus::kCmdSaveConfig)==1);
    janus::GamepadConfig restored{};CHECK(janus::gamepadFromHex(janus::gamepadHex(settings.gamepad),restored) && restored==settings.gamepad);
    auto defaults=janus::defaultGamepad();defaults[GP_MOUSE_SMOOTH]=0;gp_response_get(defaults.data(),0,defaults.data()+GP_SWITCHED_RESPONSE);CHECK(janus::gamepadFromHex(janus::gamepadHex(defaults).substr(0,GP_BASE_BYTES*2),restored) && restored==defaults);
    ConfigManager::instance().setJanusModeHotkey(0x41);CHECK(ConfigManager::instance().janusModeHotkey()==0x41);ConfigManager::instance().setJanusModeHotkey(0xec);CHECK(ConfigManager::instance().janusModeHotkey()==0xec);ConfigManager::instance().setJanusModeHotkey(0xef);CHECK(ConfigManager::instance().janusModeHotkey()==0);
    std::puts("PASS: API 9 packed profile, larger limits, complete readback, old saved profile migration and old API rejection before writes");
}

static void modeToggleTests(){
    auto owned=std::make_unique<Board>();auto* board=owned.get();board->apiVersion=8;board->pass=3;board->rate=2;
    mouse_driver::JanusDriver driver(std::make_unique<janus::JanusConnection>(std::move(owned)),false);
    mouse_driver::JanusBoardSettings settings;settings.gamepad=janus::defaultGamepad();settings.gamepad[GP_MOUSE_SMOOTH]=0;gp_response_get(settings.gamepad.data(),0,settings.gamepad.data()+GP_SWITCHED_RESPONSE);
    board->clear();auto result=performJanusOperation(driver,settings,4);
    CHECK(result.ok && result.boardMode==2);CHECK(board->mode==2 && board->pass==3 && board->rate==2);
    CHECK(board->count(janus::kCmdSetPassMode)==0 && board->count(janus::kCmdSetRate)==0 && board->count(janus::kCmdSaveConfig)==0);
    board->clear();result=performJanusOperation(driver,settings,4);CHECK(result.ok && result.boardMode==0);CHECK(board->mode==0 && board->pass==3 && board->rate==2);CHECK(board->count(janus::kCmdSetGamepad)==0 && board->count(janus::kCmdSaveConfig)==0);
    board->reject=janus::kCmdSetGamepad;board->clear();result=performJanusOperation(driver,settings,4);CHECK(!result.ok);CHECK(board->count(janus::kCmdSetMode)==0);board->reject=-1;
    board->apiVersion=7;board->clear();result=performJanusOperation(driver,settings,4);CHECK(!result.ok);CHECK(board->count(janus::kCmdSetMode)==0);
    board->mode=2;result=performJanusOperation(driver,settings,4);CHECK(result.ok && result.boardMode==0);
    JanusModeHotkey key;
    CHECK(!key.sample(0x41,1,true));CHECK(!key.sample(0x41,0,true));CHECK(key.sample(0x41,1,true));
    for(int i=0;i<100;i++)CHECK(!key.sample(0x41,1,true));
    CHECK(!key.sample(0x41,0,true));CHECK(!key.sample(0x41,1,false));CHECK(!key.sample(0x41,1,true));
    CHECK(!key.sample(0x41,-1,true));CHECK(!key.sample(0x41,1,true));CHECK(!key.sample(0x41,0,true));CHECK(key.sample(0x41,1,true));
    CHECK(!key.sample(0xe8,1,true));CHECK(!key.sample(0xe8,0,true));CHECK(key.sample(0xe8,1,true));CHECK(!key.sample(0,0,true));
    std::puts("PASS: quick mode toggles actual board mode, preserves pass/rate, never writes Flash; legacy firmware can exit gamepad mode");
    ConfigManager::instance().setJanusPauseAimWhenSwapped(true);CHECK(ConfigManager::instance().janusPauseAimWhenSwapped());
    HotkeyProfile hotkey;hotkey.group="test";hotkey.keys={"LeftMouseButton"};
    auto pressed=[](const std::vector<std::string>&){return true;};
    auto select=[&](bool enabled){return selectActiveHotkeyIndex({hotkey},"test",pressed,janusAimHotkeysPaused("JANUS",enabled,driver.connection()->gamepadLayout()));};
    CHECK(driver.connection()->gamepadLayout()==-1);CHECK(select(true)==-1);CHECK(select(false)==0);
    for(int state:{1,3,1,0}){
        board->event(janus::kEvtGamepadLayout,static_cast<uint8_t>(state));
        for(unsigned i=0;i<100 && driver.connection()->gamepadLayout()!=state;i++)std::this_thread::sleep_for(std::chrono::milliseconds(2));
        CHECK(driver.connection()->gamepadLayout()==state);CHECK(select(true)==(state==3?-1:0));CHECK(select(false)==0);
    }
    board->event(janus::kEvtGamepadLayout,3);board->physical(2,2,{0x1a});
    for(unsigned i=0;i<100 && driver.physicalKeyPressed(0x1a)!=1;i++)std::this_thread::sleep_for(std::chrono::milliseconds(2));
    CHECK(select(true)==-1);CHECK(driver.physicalKeyPressed(0x1a)==1 && driver.physicalButtonPressed(2)==1);
    CHECK(!janusAimHotkeysPaused("WINDOWS",true,3));CHECK(!janusAimHotkeysPaused("JANUS",false,3));
    board->event(janus::kEvtLinkDown,0);for(unsigned i=0;i<100 && driver.connection()->gamepadLayout()!=-1;i++)std::this_thread::sleep_for(std::chrono::milliseconds(2));CHECK(driver.connection()->gamepadLayout()==-1);
    std::puts("PASS: actual board layout pauses aim hotkeys until base layout returns; raw reads/control shortcuts remain available; disconnect invalidates layout");
}
int main(int argc,char** argv){
    QCoreApplication app(argc,argv);QTemporaryDir dir;CHECK(dir.isValid());
    configTests(dir.path());connectionTests();commandTests();networkTests();gamepadTests();modeToggleTests();api11Tests();delayTests();perKeyDelayTests();controlExtensionTests();
    std::printf("%d checks, %d failures; headless only, no hardware or desktop input\n",checks,failures);
    return failures?1:0;
}
