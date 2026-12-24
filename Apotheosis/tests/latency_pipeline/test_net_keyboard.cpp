#define WIN32_LEAN_AND_MEAN
#define _WINSOCKAPI_
#include <winsock2.h>
#include <ws2tcpip.h>
#include "mouse/net_keyboard_driver.h"
#include <array>
#include <atomic>
#include <bitset>
#include <cassert>
#include <chrono>
#include <cstring>
#include <iostream>
#include <mutex>
#include <thread>
struct Header {uint32_t uuid,random,sequence,command;};
class Box {
    SOCKET socket_=INVALID_SOCKET;std::atomic<bool> stop{false};std::thread thread;
    mutable std::mutex mutex;sockaddr_in listener{};std::array<uint8_t,12> keys{};std::bitset<256> masks;
    uint32_t expected;unsigned monitorPort=0;
public:
    unsigned port=0;std::atomic<bool> dropKeys{false};
    explicit Box(uint32_t id):expected(id){
        socket_=socket(AF_INET,SOCK_DGRAM,0);assert(socket_!=INVALID_SOCKET);DWORD timeout=50;setsockopt(socket_,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<const char*>(&timeout),sizeof(timeout));
        sockaddr_in local{};local.sin_family=AF_INET;local.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
        assert(!bind(socket_,reinterpret_cast<sockaddr*>(&local),sizeof(local)));int len=sizeof(local);assert(!getsockname(socket_,reinterpret_cast<sockaddr*>(&local),&len));port=ntohs(local.sin_port);
        thread=std::thread([this]{while(!stop){std::array<uint8_t,64> bytes{};sockaddr_in source{};int len=sizeof(source);
            const int n=recvfrom(socket_,reinterpret_cast<char*>(bytes.data()),static_cast<int>(bytes.size()),0,reinterpret_cast<sockaddr*>(&source),&len);if(n<16)continue;
            Header h{};std::memcpy(&h,bytes.data(),16);assert(h.uuid==expected);
            {std::lock_guard lock(mutex);
                if(h.command==0x123C2C2F){if(dropKeys)continue;assert(n==28);std::copy_n(bytes.begin()+16,12,keys.begin());}
                else if(h.command==0x27388020){monitorPort=h.random&65535;listener=source;listener.sin_port=htons(static_cast<u_short>(monitorPort));}
                else if(h.command==0x23234343)masks.set((h.random>>8)&255);
                else if(h.command==0x23344343)masks.reset((h.random>>8)&255);
                else assert(h.command==0xAF3C2828);
            }
            sendto(socket_,reinterpret_cast<const char*>(&h),16,0,reinterpret_cast<sockaddr*>(&source),sizeof(source));
        }});
    }
    ~Box(){stop=true;thread.join();closesocket(socket_);}
    std::array<uint8_t,12> report()const{std::lock_guard lock(mutex);return keys;}
    bool masked(unsigned key)const{std::lock_guard lock(mutex);return masks[key];}
    unsigned monitor()const{std::lock_guard lock(mutex);return monitorPort;}
    void physical(uint8_t modifier,uint8_t key){std::array<uint8_t,20> data{};data[0]=1;data[8]=2;data[9]=modifier;data[10]=key;
        std::lock_guard lock(mutex);assert(monitorPort);sendto(socket_,reinterpret_cast<const char*>(data.data()),20,0,reinterpret_cast<sockaddr*>(&listener),sizeof(listener));}
};
int main(){
    WSADATA data{};assert(!WSAStartup(MAKEWORD(2,2),&data));
    {
        Box a(0x12345678),b(0xABCDEF12);
        auto first=std::make_unique<mouse_driver::NetKeyboardDriver>("127.0.0.1",a.port,"12345678",0);
        mouse_driver::NetKeyboardDriver second("127.0.0.1",b.port,"ABCDEF12",0);
        assert(first->isOpen()&&second.isOpen()&&a.monitor()&&b.monitor()&&a.monitor()!=b.monitor());
        assert(first->keyDown(4)&&second.keyDown(5));assert(a.report()[2]==4&&b.report()[2]==5);
        assert(first->tapKey(7,5,2));assert(a.report()[2]==4&&!a.report()[3]&&!a.report()[0]&&b.report()[2]==5);
        assert(first->maskPhysicalKey(26,true)&&first->maskRealKeyboard(100));assert(a.masked(4)&&a.masked(7)&&a.masked(22)&&a.masked(26));
        assert(first->maskRealKeyboard(0));assert(!a.masked(4)&&!a.masked(7)&&!a.masked(22)&&a.masked(26));assert(first->maskPhysicalKey(26,false)&&!a.masked(26));
        a.physical(2,26);b.physical(1,4);
        for(unsigned i=0;i<100&&(first->physicalKeyPressed(26)!=1||second.physicalKeyPressed(4)!=1);i++)std::this_thread::sleep_for(std::chrono::milliseconds(2));
        assert(first->physicalKeyPressed(26)==1&&first->physicalKeyPressed(4)==0&&first->physicalKeyPressed(225)==1);
        assert(second.physicalKeyPressed(4)==1&&second.physicalKeyPressed(26)==0&&second.physicalKeyPressed(224)==1);
        a.dropKeys=true;assert(!first->keyDown(6)&&!first->lastError().empty());a.dropKeys=false;assert(first->keyUp(6)&&a.report()[2]==4);
        first.reset();assert(a.report()[2]==0&&b.report()[2]==5);assert(second.keyDown(6));assert(b.report()[2]==5&&b.report()[3]==6);
    }
    WSACleanup();std::cout<<"PASS independent NET keyboard sessions: endpoints, reports, tap ownership, physical caches, mask owners, timeout/release and closing one preserves the other\n";
}
