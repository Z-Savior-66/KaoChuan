// Actual Qt UDP service + repository kmNet client; only the serial board is simulated.
#include "kmbox_net/kmboxNet.h"
#include "mouse/janus_driver.h"
#include "JanusNetBridge.h"
#include <QCoreApplication>
#include <QUdpSocket>
#include <QHostAddress>
#include <cassert>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
std::mutex inputDeviceMutex;
std::shared_ptr<mouse_driver::JanusDriver> janusDriver;
class BoardTransport final:public janus::ITransport {
    std::mutex mutex;std::condition_variable cv;std::deque<uint8_t> queue;std::string error;
public:
    std::vector<janus::Frame> received;
    std::atomic<bool> rejectUnmask{false},rejectMove{false};std::atomic<uint8_t> wheelMask{0};
    int movedX=0,movedY=0;
    std::atomic<unsigned> api{10};std::atomic<bool> rejectResponse{false},shortResponse{false};
    janus::GamepadConfig gamepad=janus::defaultGamepad();
    std::vector<uint8_t> heldKeyboard=std::vector<uint8_t>(7,0);
    std::chrono::steady_clock::time_point lastCommand=std::chrono::steady_clock::now();
    int send(const uint8_t* bytes,size_t length)override{
        janus::Parser parser;parser.feed(bytes,length);janus::Frame f;assert(parser.pop(f));
        const auto seq=static_cast<uint8_t>(f.seq&127);uint8_t response=janus::kRespAck;std::vector<uint8_t> p{seq};
        if(f.cmd==janus::kCmdGetVersion){response=janus::kRespVersion;p={0x20,1,0x9A,0x24,0x2F,0x5C,0xFF,1,0,0,0,seq};}
        if(f.cmd==janus::kCmdGetApiVersion){response=janus::kRespApiVersion;p={static_cast<uint8_t>(api.load()),0,0,seq};}
        if(f.cmd==janus::kCmdSetGamepad)assert(gp_decode(f.payload.data(),static_cast<uint16_t>(f.payload.size()),gamepad.data()));
        if(f.cmd==janus::kCmdSetGamepadResponse){
            if(rejectResponse){response=janus::kRespNak;p={seq,3};}
            else assert(gp_response_set(gamepad.data(),1,f.payload.data()));
        }
        if(f.cmd==janus::kCmdGetGamepad){
            uint8_t wire[GP_WIRE_BYTES];auto n=gp_encode(gamepad.data(),wire,1);assert(n);response=janus::kRespGamepad;p.assign(wire,wire+n);p.push_back(seq);
        }
        if(f.cmd==janus::kCmdGetGamepadResponse){
            response=janus::kRespGamepadResponse;p.assign(gamepad.begin()+GP_SWITCHED_RESPONSE,gamepad.end());if(shortResponse)p.pop_back();p.push_back(seq);
        }
        if(f.cmd==janus::kCmdMaskAxis && f.payload[0]==8){
            if(!f.payload[1] && rejectUnmask){response=janus::kRespNak;p={seq,3};}
            else wheelMask=f.payload[1];
        }
        if(f.cmd==janus::kCmdMoveRaw && rejectMove){response=janus::kRespNak;p={seq,3};}
        const auto reply=janus::buildFrame(response,seq,false,p);
        {std::lock_guard lock(mutex);received.push_back(f);
            if(std::chrono::steady_clock::now()-lastCommand>std::chrono::milliseconds(500))heldKeyboard.assign(7,0);
            lastCommand=std::chrono::steady_clock::now();
            if(f.cmd==janus::kCmdKeyAbs && response==janus::kRespAck)heldKeyboard=f.payload;
            // Reproduce early firmware: the 8-byte raw-frame request receives
            // an ACK but has no effect. Native move/button commands still work.
            if(f.cmd==janus::kCmdMoveRaw && response==janus::kRespAck){movedX+=static_cast<int16_t>(janus::getU16(f.payload.data()));movedY+=static_cast<int16_t>(janus::getU16(f.payload.data()+2));}
            queue.insert(queue.end(),reply.begin(),reply.end());}cv.notify_one();return static_cast<int>(length);
    }
    int recv(uint8_t* data,size_t capacity)override{
        std::unique_lock lock(mutex);cv.wait_for(lock,std::chrono::milliseconds(1),[&]{return !queue.empty();});
        auto n=std::min(capacity,queue.size());for(size_t i=0;i<n;i++){data[i]=queue.front();queue.pop_front();}return static_cast<int>(n);
    }
    void push(uint8_t cmd,const std::vector<uint8_t>& payload){
        auto f=janus::buildFrame(cmd,0,false,payload);{std::lock_guard lock(mutex);queue.insert(queue.end(),f.begin(),f.end());}cv.notify_one();
    }
    unsigned count(uint8_t cmd){std::lock_guard lock(mutex);unsigned n=0;for(const auto& f:received)n+=f.cmd==cmd;return n;}
    std::pair<int,int> movement(){std::lock_guard lock(mutex);return {movedX,movedY};}
    std::vector<uint8_t> keyboard(){std::lock_guard lock(mutex);
        if(std::chrono::steady_clock::now()-lastCommand>std::chrono::milliseconds(500))heldKeyboard.assign(7,0);
        return heldKeyboard;}
    std::vector<uint8_t> last(uint8_t cmd){std::lock_guard lock(mutex);for(auto i=received.rbegin();i!=received.rend();i++)if(i->cmd==cmd)return i->payload;return {};}
    bool ok()const override{return true;}const char* name()const override{return "simulated serial Janus";}
    const std::string& lastError()const override{return error;}void setRecvTimeout(int)override{}
};
int main(int argc,char** argv){
    QCoreApplication app(argc,argv);auto transport=std::make_unique<BoardTransport>();auto* board=transport.get();
    janusDriver=mouse_driver::JanusDriver::openVerified(std::make_unique<janus::JanusConnection>(std::move(transport)),false,{});
    assert(janusDriver && janusDriver->isOpen());
    auto independent=janus::defaultGamepad();uint8_t switched[GP_RESPONSE_BYTES];gp_response_get(independent.data(),1,switched);
    gp_response_set_parameter(switched,GPR_GAIN,321);switched[GPR_DEADZONE]=0;assert(gp_response_set(independent.data(),1,switched));
    board->api=9;auto settingsCount=board->count(janus::kCmdSetGamepad);
    assert(!janusDriver->setGamepad(independent));assert(board->count(janus::kCmdSetGamepad)==settingsCount);
    board->api=10;assert(janusDriver->setGamepad(independent));janus::GamepadConfig verified{};assert(janusDriver->queryGamepad(verified) && verified==independent);
    board->shortResponse=true;assert(!janusDriver->queryGamepad(verified) && verified==independent);board->shortResponse=false;
    board->rejectResponse=true;assert(!janusDriver->setGamepad(independent));board->rejectResponse=false;assert(janusDriver->setGamepad(independent));
    assert(janusDriver->queryGamepad(verified) && verified==independent);
    puts("Independent response transport: API9 rejects before write, API10 full readback, NAK and truncated-reply rejection passed");
    janus::Frame oldAck;assert(janusDriver->connection()->request(janus::kCmdMouseRawFrame,true,{0,1,0,0,0,0,0,0},janus::kRespAck,oldAck,150));
    assert(oldAck.cmd==janus::kRespAck && board->movement()==std::pair(0,0));
    QUdpSocket reserve;assert(reserve.bind(QHostAddress::LocalHost,0));unsigned port=reserve.localPort();reserve.close();
    JanusNetBridge bridge;assert(bridge.start("127.0.0.1",port,"1A2B3C4D"));
    char ip[]="127.0.0.1",uuid[]="1A2B3C4D";auto text=std::to_string(port);assert(kmNet_init(ip,text.data(),uuid)==0);
    assert(kmNet_mouse_move(123,-456)==0);auto mouse=board->last(janus::kCmdMoveRaw);
    assert(mouse.size()==4 && int16_t(janus::getU16(mouse.data()))==123 && int16_t(janus::getU16(mouse.data()+2))==-456);
    assert(board->movement()==std::pair(123,-456));
    assert(board->count(janus::kCmdMouseRawFrame)==1); // The bridge never used the broken primitive.
    auto count=board->count(janus::kCmdMoveRaw);
    extern client_tx tx;extern SOCKADDR_IN addrSrv;
    assert(sendto(sockClientfd,reinterpret_cast<char*>(&tx),72,0,reinterpret_cast<sockaddr*>(&addrSrv),sizeof(addrSrv))==72);
    char response[32];assert(recv(sockClientfd,response,sizeof(response),0)==16);assert(board->count(janus::kCmdMoveRaw)==count);
    assert(kmNet_mouse_move(-32768,32767)==0);
    board->rejectMove=true;assert(kmNet_mouse_move(1,1)!=0);board->rejectMove=false;
    assert(kmNet_mouse_move(1,1)==0);
    assert(kmNet_keydown(4)==0);assert(board->last(janus::kCmdKeyAbs)[1]==4);
    std::this_thread::sleep_for(std::chrono::milliseconds(650));assert(board->keyboard()[1]==4);
    assert(kmNet_unmask_all()==0);assert(board->last(janus::kCmdKeyAbs)[1]==4);
    assert(kmNet_keyup(4)==0);assert(board->last(janus::kCmdKeyAbs)==std::vector<uint8_t>(7,0));
    const auto packet=[&](int length){
        assert(sendto(sockClientfd,reinterpret_cast<char*>(&tx),length,0,reinterpret_cast<sockaddr*>(&addrSrv),sizeof(addrSrv))==length);
        cmd_head_t reply{};assert(recv(sockClientfd,reinterpret_cast<char*>(&reply),sizeof(reply),0)==16);
        return reply.cmd==tx.head.cmd && reply.indexpts==tx.head.indexpts;
    };
    tx.head.indexpts++;tx.head.cmd=cmd_mouse_move;tx.cmd_mouse={};tx.cmd_mouse.x=37;tx.cmd_mouse.y=-19;
    assert(packet(32));mouse=board->last(janus::kCmdMoveRaw);
    assert(int16_t(janus::getU16(mouse.data()))==37 && int16_t(janus::getU16(mouse.data()+2))==-19);
    count=board->count(janus::kCmdMoveRaw);assert(packet(32));assert(board->count(janus::kCmdMoveRaw)==count);
    for(int malformed:{31,33,71,73}){tx.head.indexpts++;assert(!packet(malformed));assert(board->count(janus::kCmdMoveRaw)==count);}
    tx.head.indexpts++;tx.head.cmd=cmd_keyboard_all;tx.cmd_keyboard={};tx.cmd_keyboard.ctrl=2;tx.cmd_keyboard.button[0]=5;
    assert(packet(24));assert(board->last(janus::kCmdKeyAbs)==std::vector<uint8_t>({2,5,0,0,0,0,0}));
    assert(kmNet_keyup(5)==0);
    assert(kmNet_mouse_left(1)==0);assert(janusDriver->button(2,true));
    assert(board->last(janus::kCmdButtonAbs)==std::vector<uint8_t>({3})); // Shared driver cache follows NET absolute state.
    assert(kmNet_mouse_left(0)==0);
    assert(kmNet_lcd_color(0)!=0); // Unsupported requests must never receive success.
    assert(kmNet_mask_mouse_wheel(1)==0);assert(board->last(janus::kCmdMaskAxis)==std::vector<uint8_t>({8,1}));
    board->rejectUnmask=true;assert(kmNet_unmask_all()!=0);assert(board->wheelMask==1);
    board->rejectUnmask=false;assert(kmNet_unmask_all()==0);assert(board->wheelMask==0);
    assert(kmNet_mask_mouse_wheel(1)==0);
    reserve.bind(QHostAddress::LocalHost,0);unsigned monitor=reserve.localPort();reserve.close();
    assert(kmNet_monitor(static_cast<short>(monitor))==0);
    board->push(janus::kAsyncButton,{1,0});board->push(janus::kAsyncKey,{2,4,0,0,0,0,0});
    for(int n=0;n<100 && kmNet_monitor_mouse_left()!=1;n++)std::this_thread::sleep_for(std::chrono::milliseconds(5));
    assert(kmNet_monitor_mouse_left()==1 && kmNet_monitor_keyboard(4)==1);
    assert(kmNet_monitor(0)==0);assert(kmNet_unmask_all()==0);
    assert(board->last(janus::kCmdMaskAxis)==std::vector<uint8_t>({8,0}));
    assert(kmNet_mouse_left(1)==0);bridge.stop();assert(board->last(janus::kCmdButtonAbs)==std::vector<uint8_t>({0}));
    kmNet_close();janusDriver.reset();
    puts("PASS: real kmNet client -> Qt UDP bridge -> simulated early-firmware board: native movement, button cache, full/compact packets, negative endpoint, deduplication, NAK propagation, held keys, masks, monitor and cleanup");
}
