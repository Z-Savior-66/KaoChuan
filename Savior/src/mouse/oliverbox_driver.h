#pragma once

#include "mouse_driver.h"
#include "oliverbox_protocol.h"
#include "oliverbox_input.h"
#include <atomic>
#include <bitset>
#include <mutex>
#include <thread>

namespace mouse_driver {

class OliverBoxDriver final : public IDriver {
public:
    OliverBoxDriver();
    ~OliverBoxDriver() override;
    const char* name() const override { return "OLIVERBOX"; }
    uint32_t capabilities() const override {
        return kCapMove|kCapButtonLeft|kCapButtonRight|kCapButtonMiddle|kCapButtonSide|kCapWheel|kCapKeyboard|kCapPhysicalRead|kCapKeyboardMask;
    }
    bool isOpen() const override { return ready_.load(); }
    std::string lastError() const override;
    bool move(int dx,int dy) override;
    bool wheel(int delta) override;
    bool button(int button,bool down) override;
    bool leftDown() override { return button(1,true); }
    bool leftUp() override { return button(1,false); }
    bool rightDown() override { return button(2,true); }
    bool rightUp() override { return button(2,false); }
    bool middleDown() override { return button(3,true); }
    bool middleUp() override { return button(3,false); }
    bool keyDown(int usage) override { return changeKey(usage,true); }
    bool keyUp(int usage) override { return changeKey(usage,false); }
    bool tapKey(int usage,int holdMs,int modifiers) override;
    bool maskRealKeyboard(int durationMs) override;
    bool keyboardMaskExpires() const override { return false; }
    bool maskPhysicalButton(int button,bool enabled) override;
    bool maskPhysicalKey(int usage,bool enabled) override;
    bool maskPhysicalAxis(int axis,bool enabled) override;
    int physicalButtonPressed(int button) const override;
    int physicalKeyPressed(int usage) const override;
    bool physicalMouseAvailable() const;
    bool physicalKeyboardAvailable() const;
private:
    struct Device;
    using Keys=std::bitset<232>;
    bool changeKey(int usage,bool down);
    bool sendKeys(const Keys& keys);
    bool sendKeyboardMaskBitmapLocked();
    bool send(const oliverbox::Frame& frame);
    void disconnect(std::string error);
    void monitorPhysical();
    std::unique_ptr<Device> device_;
    std::mutex txMutex_;
    mutable std::mutex stateMutex_;
    std::mutex taps_;
    std::atomic<bool> ready_{false};
    std::string error_;
    uint8_t sequence_=0,buttons_=0,mouseMask_=0;
    bool allKeyboardMasked_=false;
    Keys held_,tapped_;
    std::bitset<256> maskedKeys_;
    oliverbox::PhysicalInput physical_;
    std::atomic<bool> stopMonitor_{false};
    std::thread monitorThread_;
};

}
