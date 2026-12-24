#pragma once
#include "mouse_driver.h"
#include "MakcuNew.h"
#include <mutex>
#include <set>
namespace mouse_driver {
class BinaryKeyboardDriver final : public IDriver {
    std::unique_ptr<MakcuNewConnection> conn_;
    std::mutex mutex_;
    std::set<int> held_;
    bool change(int key,bool down) {
        std::lock_guard lock(mutex_);
        if(key<4||key>231||!isOpen())return false;
        auto next=held_;if(down)next.insert(key);else next.erase(key);
        uint8_t modifiers=0;std::array<uint8_t,6> keys{};size_t n=0;
        for(int k:next){if(k>=224)modifiers|=1u<<(k-224);else {if(n==keys.size())return false;keys[n++]=static_cast<uint8_t>(k);}}
        if(!conn_->sendKeyboardReport(modifiers,keys))return false;
        held_=std::move(next);return true;
    }
public:
    BinaryKeyboardDriver(const std::string& port,unsigned baud):conn_(std::make_unique<MakcuNewConnection>(port,baud)){}
    ~BinaryKeyboardDriver(){if(isOpen()){conn_->sendKeyboardReport(0,{});conn_->maskOff();}}
    const char* name() const override { return "MAKCUNEW"; }
    uint32_t capabilities() const override { return kCapKeyboard|kCapKeyboardMask; }
    bool isOpen() const override { return conn_&&conn_->isOpen(); }
    std::string lastError() const override { return isOpen()?"":"Keyboard binary session unavailable"; }
    bool move(int,int) override { return false; }
    bool leftDown() override{return false;}bool leftUp() override{return false;}
    bool rightDown() override{return false;}bool rightUp() override{return false;}
    bool middleDown() override{return false;}bool middleUp() override{return false;}
    bool tapKey(int k,int ms,int mod) override { return isOpen()&&conn_->tapKey(k,ms,mod); }
    bool keyDown(int k) override { return change(k,true); }
    bool keyUp(int k) override { return change(k,false); }
    bool maskRealKeyboard(int ms) override { return isOpen()&&(ms>0?conn_->mask(ms):conn_->maskOff()); }
};
}
