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
    std::atomic<bool> rejectUnmask{false};std::atomic<uint8_t> wheelMask{0};
    int send(const uint8_t* bytes,size_t length)override{
        janus::Parser parser;parser.feed(bytes,length);janus::Frame f;assert(parser.pop(f));
        const auto seq=static_cast<uint8_t>(f.seq&127);uint8_t response=janus::kRespAck;std::vector<uint8_t> p{seq};
        if(f.cmd==janus::kCmdGetVersion){response=janus::kRespVersion;p={0x20,1,0x9A,0x24,0x2F,0x5C,0xFF,1,0,0,0,seq};}
        if(f.cmd==janus::kCmdMaskAxis && f.payload[0]==8){
            if(!f.payload[1] && rejectUnmask){response=janus::kRespNak;p={seq,3};}
            else wheelMask=f.payload[1];
        }
        const auto reply=janus::buildFrame(response,seq,false,p);
        {std::lock_guard lock(mutex);received.push_back(f);queue.insert(queue.end(),reply.begin(),reply.end());}cv.notify_one();return static_cast<int>(length);
    }
    int recv(uint8_t* data,size_t capacity)override{
        std::unique_lock lock(mutex);cv.wait_for(lock,std::chrono::milliseconds(1),[&]{return !queue.empty();});
        auto n=std::min(capacity,queue.size());for(size_t i=0;i<n;i++){data[i]=queue.front();queue.pop_front();}return static_cast<int>(n);
    }
    void push(uint8_t cmd,const std::vector<uint8_t>& payload){
        auto f=janus::buildFrame(cmd,0,false,payload);{std::lock_guard lock(mutex);queue.insert(queue.end(),f.begin(),f.end());}cv.notify_one();
    }
    unsigned count(uint8_t cmd){std::lock_guard lock(mutex);unsigned n=0;for(const auto& f:received)n+=f.cmd==cmd;return n;}
    std::vector<uint8_t> last(uint8_t cmd){std::lock_guard lock(mutex);for(auto i=received.rbegin();i!=received.rend();i++)if(i->cmd==cmd)return i->payload;return {};}
    bool ok()const override{return true;}const char* name()const override{return "simulated serial Janus";}
    const std::string& lastError()const override{return error;}void setRecvTimeout(int)override{}
};
int main(int argc,char** argv){
    QCoreApplication app(argc,argv);auto transport=std::make_unique<BoardTransport>();auto* board=transport.get();
    janusDriver=mouse_driver::JanusDriver::openVerified(std::make_unique<janus::JanusConnection>(std::move(transport)),false,{});
    assert(janusDriver && janusDriver->isOpen());
    QUdpSocket reserve;assert(reserve.bind(QHostAddress::LocalHost,0));unsigned port=reserve.localPort();reserve.close();
    JanusNetBridge bridge;assert(bridge.start("127.0.0.1",port,"1A2B3C4D"));
    char ip[]="127.0.0.1",uuid[]="1A2B3C4D";auto text=std::to_string(port);assert(kmNet_init(ip,text.data(),uuid)==0);
    const auto moves=board->count(janus::kCmdMoveRaw),buttons=board->count(janus::kCmdButtonAbs);
    assert(kmNet_mouse_move(123,-456)==0);const auto mouse=board->last(janus::kCmdMoveRaw);
    assert(mouse.size()==4 && int16_t(janus::getU16(mouse.data()))==123 && int16_t(janus::getU16(mouse.data()+2))==-456);
    assert(board->count(janus::kCmdMoveRaw)==moves+1 && board->count(janus::kCmdButtonAbs)==buttons+1);
    assert(board->count(janus::kCmdMouseRawFrame)==0 && board->last(janus::kCmdButtonAbs)==std::vector<uint8_t>({0}));
    extern client_tx tx;extern SOCKADDR_IN addrSrv;
    assert(sendto(sockClientfd,reinterpret_cast<char*>(&tx),72,0,reinterpret_cast<sockaddr*>(&addrSrv),sizeof(addrSrv))==72);
    char response[32];assert(recv(sockClientfd,response,sizeof(response),0)==16);
    assert(board->count(janus::kCmdMoveRaw)==moves+1 && board->count(janus::kCmdButtonAbs)==buttons+1);
    assert(kmNet_keydown(4)==0);assert(board->last(janus::kCmdKeyAbs)[1]==4);
    std::this_thread::sleep_for(std::chrono::milliseconds(650));assert(board->last(janus::kCmdKeyAbs)[1]==4);
    assert(kmNet_unmask_all()==0);assert(board->last(janus::kCmdKeyAbs)[1]==4);
    assert(kmNet_keyup(4)==0);assert(board->last(janus::kCmdKeyAbs)==std::vector<uint8_t>(7,0));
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
    puts("PASS: real kmNet client -> Qt UDP bridge -> simulated Janus: movement, deduplication, held key/release, wheel mask, monitor cookie/data and stop cleanup");
}
