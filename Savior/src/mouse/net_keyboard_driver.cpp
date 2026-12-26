#define WIN32_LEAN_AND_MEAN
#define _WINSOCKAPI_
#include <winsock2.h>
#include <ws2tcpip.h>
#include "net_keyboard_driver.h"
#include <algorithm>
#include <atomic>
#include <bitset>
#include <chrono>
#include <cstring>
#include <mutex>
#include <thread>
#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif
namespace mouse_driver {
namespace {
constexpr uint32_t connectCommand=0xAF3C2828,keyboardCommand=0x123C2C2F,monitorCommand=0x27388020,maskCommand=0x23234343,unmaskCommand=0x23344343;
struct Header {uint32_t uuid,random,sequence,command;};static_assert(sizeof(Header)==16);
bool validKey(int key){return key>=4&&key<=231;}
void disableConnReset(SOCKET sock){if(sock==INVALID_SOCKET)return;BOOL b=FALSE;DWORD n=0;WSAIoctl(sock,SIO_UDP_CONNRESET,&b,sizeof(b),nullptr,0,&n,nullptr,nullptr);}
}
struct NetKeyboardDriver::State {
    SOCKET command=INVALID_SOCKET,monitor=INVALID_SOCKET;sockaddr_in peer{};bool winsock=false;
    mutable std::mutex io;std::mutex physicalMutex;
    std::atomic<bool> open{false},stop{false},monitoring{false};std::thread reader;
    uint32_t uuid=0,sequence=0;std::string error;
    std::bitset<256> held,hotkeyMask,automaticMask,appliedMask,uncertainMask;
    std::array<unsigned,256> taps{};std::array<uint8_t,12> physical{};bool physicalValid=false;
    void drainCommand(){
        for(int i=0;i<64;++i){
            u_long avail=0;if(ioctlsocket(command,FIONREAD,&avail)!=0||avail==0)break;
            std::array<uint8_t,128> dump{};const int n=::recv(command,reinterpret_cast<char*>(dump.data()),static_cast<int>(dump.size()),0);
            if(n<0){const int wsa=WSAGetLastError();if(wsa==WSAECONNRESET||wsa==WSAEMSGSIZE)continue;break;}
        }
    }
    bool request(uint32_t code,uint32_t argument,const uint8_t* data=nullptr,size_t size=0,int timeoutMs=250){
        drainCommand();
        Header header{uuid,argument,++sequence,code};std::array<uint8_t,64> packet{};std::memcpy(packet.data(),&header,16);
        if(size)std::memcpy(packet.data()+16,data,size);
        if(::send(command,reinterpret_cast<const char*>(packet.data()),static_cast<int>(16+size),0)!=static_cast<int>(16+size)){error="NET 键盘发送失败";return false;}
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(timeoutMs);
        do {
            const auto now=std::chrono::steady_clock::now();
            if(now>=deadline)break;
            const auto remainUs=std::chrono::duration_cast<std::chrono::microseconds>(deadline-now).count();
            fd_set rfds;FD_ZERO(&rfds);FD_SET(command,&rfds);
            timeval tv{static_cast<long>(remainUs/1000000),static_cast<long>(remainUs%1000000)};
            const int ready=select(0,&rfds,nullptr,nullptr,&tv);
            if(ready==0)break;
            if(ready==SOCKET_ERROR){const int wsa=WSAGetLastError();if(wsa==WSAECONNRESET||wsa==WSAEMSGSIZE||wsa==WSAEINTR)continue;break;}
            std::array<uint8_t,64> reply{};int n=::recv(command,reinterpret_cast<char*>(reply.data()),static_cast<int>(reply.size()),0);
            if(n<0){const int wsa=WSAGetLastError();if(wsa==WSAECONNRESET||wsa==WSAEMSGSIZE)continue;break;}
            if(n>=16){Header got{};std::memcpy(&got,reply.data(),16);if(got.command==code&&got.sequence==header.sequence){error.clear();return true;}}
        }while(std::chrono::steady_clock::now()<deadline);
        error="NET 键盘回复超时或序号不匹配";return false;
    }
    bool report(){
        std::array<uint8_t,12> data{};size_t n=0;
        for(unsigned key=4;key<232;key++)if(held[key]||taps[key]){
            if(key>=224)data[0]|=static_cast<uint8_t>(1u<<(key-224));else if(n<6){data[2+n++]=static_cast<uint8_t>(key);}
        }return request(keyboardCommand,sequence*1664525u+1013904223u,data.data(),data.size());
    }
    bool syncMask(){
        const auto desired=hotkeyMask|automaticMask;bool ok=true;
        for(unsigned key=4;key<232;key++)if(desired[key]!=appliedMask[key]||uncertainMask[key]){
            uncertainMask.set(key);
            if(request(desired[key]?maskCommand:unmaskCommand,key<<8)){appliedMask[key]=desired[key];uncertainMask.reset(key);}else ok=false;
        }return ok;
    }
    void listen(){
        while(!stop){std::array<uint8_t,64> data{};sockaddr_in source{};int sourceSize=sizeof(source);
            int n=recvfrom(monitor,reinterpret_cast<char*>(data.data()),static_cast<int>(data.size()),0,reinterpret_cast<sockaddr*>(&source),&sourceSize);
            // Legacy NET monitor: eight-byte mouse report followed by twelve-byte keyboard report.
            if(n>=20&&source.sin_addr.s_addr==peer.sin_addr.s_addr){std::lock_guard lock(physicalMutex);std::copy_n(data.begin()+8,12,physical.begin());physicalValid=true;}
        }
    }
};
NetKeyboardDriver::NetKeyboardDriver(const std::string& ip,unsigned port,const std::string& id,unsigned monitorPort):s(std::make_unique<State>()){
    if(id.size()!=8||!port||port>65535||monitorPort>65535){s->error="NET 副盒子需要有效端口与 8 位十六进制 UUID";return;}
    for(char c:id){unsigned v=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:16;if(v>15){s->error="NET UUID 必须为 8 位十六进制数";return;}s->uuid=(s->uuid<<4)|v;}
    WSADATA info{};if(WSAStartup(MAKEWORD(2,2),&info)){s->error="NET 键盘网络初始化失败";return;}s->winsock=true;
    s->peer.sin_family=AF_INET;s->peer.sin_port=htons(static_cast<u_short>(port));
    if(inet_pton(AF_INET,ip.c_str(),&s->peer.sin_addr)!=1){s->error="NET 副盒子 IPv4 地址无效";return;}
    s->command=socket(AF_INET,SOCK_DGRAM,0);DWORD timeout=200;
    if(s->command==INVALID_SOCKET||::connect(s->command,reinterpret_cast<sockaddr*>(&s->peer),sizeof(s->peer))||setsockopt(s->command,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<const char*>(&timeout),sizeof(timeout))){s->error="NET 键盘控制通道打开失败";return;}
    disableConnReset(s->command);
    bool connected=false;
    for(int attempt=0;attempt<8;++attempt){if(s->request(connectCommand,0,nullptr,0,500)){connected=true;break;}}
    if(!connected)return;
    s->open=true;
    s->monitor=socket(AF_INET,SOCK_DGRAM,0);sockaddr_in local{};local.sin_family=AF_INET;local.sin_port=htons(static_cast<u_short>(monitorPort));BOOL exclusive=TRUE;
    if(s->monitor==INVALID_SOCKET||setsockopt(s->monitor,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,reinterpret_cast<const char*>(&exclusive),sizeof(exclusive))||setsockopt(s->monitor,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<const char*>(&timeout),sizeof(timeout))||bind(s->monitor,reinterpret_cast<sockaddr*>(&local),sizeof(local))){s->error="NET 副盒子监听端口被占用，键盘回读不可用";return;}
    disableConnReset(s->monitor);
    int length=sizeof(local);getsockname(s->monitor,reinterpret_cast<sockaddr*>(&local),&length);
    if(!s->request(monitorCommand,0xAA550000u|ntohs(local.sin_port)))return;
    s->monitoring=true;s->reader=std::thread([state=s.get()]{state->listen();});
}
NetKeyboardDriver::~NetKeyboardDriver(){
    if(s->open){std::lock_guard lock(s->io);s->held.reset();s->taps.fill(0);s->report();s->hotkeyMask.reset();s->automaticMask.reset();s->syncMask();if(s->monitoring)s->request(monitorCommand,0);}
    s->stop=true;if(s->reader.joinable())s->reader.join();
    if(s->monitor!=INVALID_SOCKET)closesocket(s->monitor);if(s->command!=INVALID_SOCKET)closesocket(s->command);if(s->winsock)WSACleanup();
}
uint32_t NetKeyboardDriver::capabilities()const{return kCapKeyboard|kCapKeyboardMask|(s->monitoring?kCapPhysicalRead:0);}
bool NetKeyboardDriver::isOpen()const{return s->open;}
std::string NetKeyboardDriver::lastError()const{std::lock_guard lock(s->io);return s->error;}
bool NetKeyboardDriver::keyDown(int key){if(!isOpen()||!validKey(key))return false;std::lock_guard lock(s->io);s->held.set(key);return s->report();}
bool NetKeyboardDriver::keyUp(int key){if(!isOpen()||!validKey(key))return false;std::lock_guard lock(s->io);s->held.reset(key);return s->report();}
bool NetKeyboardDriver::tapKey(int key,int ms,int modifiers){
    if(!isOpen()||!validKey(key))return false;
    {std::lock_guard lock(s->io);++s->taps[key];for(unsigned i=0;i<8;i++)if(modifiers&(1<<i))++s->taps[224+i];if(!s->report()){--s->taps[key];for(unsigned i=0;i<8;i++)if(modifiers&(1<<i))--s->taps[224+i];s->report();return false;}}
    std::this_thread::sleep_for(std::chrono::milliseconds(std::clamp(ms,1,2000)));
    std::lock_guard lock(s->io);--s->taps[key];for(unsigned i=0;i<8;i++)if(modifiers&(1<<i))--s->taps[224+i];return s->report();
}
bool NetKeyboardDriver::maskPhysicalKey(int key,bool enabled){if(!isOpen()||!validKey(key))return false;std::lock_guard lock(s->io);s->hotkeyMask[key]=enabled;return s->syncMask();}
bool NetKeyboardDriver::maskRealKeyboard(int ms){if(!isOpen())return false;std::lock_guard lock(s->io);for(int key:{4,7,22,26})s->automaticMask[key]=ms>0;return s->syncMask();}
int NetKeyboardDriver::physicalKeyPressed(int key)const{
    if(!isOpen()||!validKey(key))return -1;std::lock_guard lock(s->physicalMutex);if(!s->physicalValid)return -1;
    if(key>=224)return (s->physical[1]>>(key-224))&1u;
    return std::find(s->physical.begin()+2,s->physical.end(),key)!=s->physical.end();
}
}
