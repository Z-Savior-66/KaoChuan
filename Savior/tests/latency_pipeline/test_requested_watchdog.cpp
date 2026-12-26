#include "config/config.h"
#include "mouse/janus_driver.h"
#include "runtime/janus_watchdog.h"
#include "runtime/config_snapshot.h"
#include "runtime/log_policy.h"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
std::mutex inputDeviceMutex;
std::shared_ptr<mouse_driver::JanusDriver> janusDriver;
std::shared_ptr<mouse_driver::IDriver> secondaryInputDriver;
std::atomic<bool> shouldExit{false},janusMouseAttempted{true},janusKeyboardAttempted{true},enabled{false};
std::atomic<unsigned> reconnects[2];
struct Trace {std::atomic<unsigned> versions{0}; std::atomic<bool> portOpen{false};};
class Board final:public janus::ITransport {
    std::mutex mutex;std::condition_variable cv;std::deque<uint8_t> queue;
    bool healthy;std::shared_ptr<Trace> trace;
public:
    Board(bool value,std::shared_ptr<Trace> t):healthy(value),trace(std::move(t)){assert(!trace->portOpen.exchange(true));}
    ~Board() override {assert(trace->portOpen.exchange(false));}
    int send(const uint8_t* data,size_t length)override{
        janus::Parser parser;janus::Frame f;parser.feed(data,length);assert(parser.pop(f));
        const auto seq=f.seq&127;std::vector<uint8_t> payload{static_cast<uint8_t>(seq)};auto cmd=janus::kRespAck;
        if(f.cmd==janus::kCmdGetVersion){++trace->versions;if(!healthy)return static_cast<int>(length);
            cmd=janus::kRespVersion;payload={0x23,1,0x9A,0x24,0x2F,0x5C,0xFF,1,0,0,0,static_cast<uint8_t>(seq)};}
        if(f.ackRequested()){
            const auto reply=janus::buildFrame(cmd,static_cast<uint8_t>(seq),false,payload);
            {std::lock_guard lock(mutex);queue.insert(queue.end(),reply.begin(),reply.end());
             if(f.cmd==janus::kCmdSubAsync){const auto held=janus::buildFrame(janus::kAsyncButton,0,false,{1,0});
                 queue.insert(queue.end(),held.begin(),held.end());}}
            cv.notify_one();
        }return static_cast<int>(length);
    }
    int recv(uint8_t* out,size_t capacity)override{
        std::unique_lock lock(mutex);cv.wait_for(lock,std::chrono::milliseconds(1),[&]{return !queue.empty();});
        const auto n=std::min(capacity,queue.size());for(size_t i=0;i<n;i++){out[i]=queue.front();queue.pop_front();}return static_cast<int>(n);
    }
    bool ok()const override{return true;}void setRecvTimeout(int)override{}
    const char* name()const override{return "watchdog fixture";}
    const std::string& lastError()const override{static const std::string none;return none;}
};
std::shared_ptr<mouse_driver::JanusDriver> driver(bool healthy,std::shared_ptr<Trace> trace){
    return std::make_shared<mouse_driver::JanusDriver>(std::make_unique<janus::JanusConnection>(std::make_unique<Board>(healthy,std::move(trace))),false);
}
std::shared_ptr<Trace> ports[2];
void reconnectMouseDevice(){std::lock_guard lock(inputDeviceMutex);janusDriver.reset();janusDriver=driver(true,ports[0]);++reconnects[0];}
void reconnectKeyboardDevice(){std::lock_guard lock(inputDeviceMutex);secondaryInputDriver.reset();secondaryInputDriver=driver(true,ports[1]);++reconnects[1];}
namespace runtime_config {
void publish(){}
std::shared_ptr<const Config> read(){auto cfg=std::make_shared<Config>();cfg->input_method="JANUS";cfg->secondary_box.enabled=true;cfg->secondary_box.method="JANUS";cfg->janus_auto_reconnect=enabled.load();return cfg;}
}
int main(int argc,char** argv){
    QCoreApplication app(argc,argv);QTemporaryDir temp;assert(temp.isValid());
    const auto previous=std::filesystem::current_path();std::filesystem::current_path(temp.path().toStdString());
    runtime::diskLogsEnabled=true;
    auto a=std::make_shared<Trace>(),b=std::make_shared<Trace>();ports[0]=a;ports[1]=b;janusDriver=driver(false,a);secondaryInputDriver=driver(false,b);
    std::thread worker(runtime::janusWatchdog);
    std::this_thread::sleep_for(std::chrono::milliseconds(350));assert(!a->versions&&!b->versions&&!reconnects[0]&&!reconnects[1]);
    assert(janusDriver->physicalButtonPressed(1)==1 && secondaryInputDriver->physicalButtonPressed(1)==1);
    enabled=true;const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(9);
    const auto freshnessDeadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
    bool staleCleared=false;
    while(std::chrono::steady_clock::now()<freshnessDeadline){
        {std::lock_guard lock(inputDeviceMutex);
         staleCleared=janusDriver->physicalButtonPressed(1)==-1 && secondaryInputDriver->physicalButtonPressed(1)==-1;}
        if(staleCleared)break;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    assert(staleCleared && !reconnects[0] && !reconnects[1]);
    while((!reconnects[0]||!reconnects[1])&&std::chrono::steady_clock::now()<deadline)std::this_thread::sleep_for(std::chrono::milliseconds(10));
    shouldExit=true;worker.join();assert(reconnects[0]==1&&reconnects[1]==1&&a->versions==3&&b->versions==3);
    std::ifstream log("logs/janus_connection.log");const std::string contents((std::istreambuf_iterator<char>(log)),{});
    assert(contents.find("role=mouse event=reconnect failures=3")!=std::string::npos&&contents.find("role=keyboard event=reconnect failures=3")!=std::string::npos);
    if(argc>1){std::ofstream saved(std::filesystem::absolute(argv[1]));saved<<contents;}
    janusDriver.reset();secondaryInputDriver.reset();std::filesystem::current_path(previous);
    std::cout<<"PASS Janus background health: disabled means no probes; each role reconnects after exactly 3 failed replies; independent recovery and diagnostic logs\n";
}
