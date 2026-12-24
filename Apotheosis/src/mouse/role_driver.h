#pragma once
#include "mouse_driver.h"

namespace mouse_driver {
// The explicit keyboard endpoint never falls back to the mouse endpoint.
class RoleDriver final : public IDriver {
    std::shared_ptr<IDriver> mouse_, keyboard_;
public:
    RoleDriver(std::shared_ptr<IDriver> mouse,std::shared_ptr<IDriver> keyboard)
        :mouse_(std::move(mouse)),keyboard_(std::move(keyboard)){}
    const char* name() const override { return mouse_?mouse_->name():"ROLE"; }
    uint32_t capabilities() const override {
        constexpr auto kb=kCapKeyboard|kCapKeyboardMask;
        return (mouse_?(mouse_->capabilities()&~kb):0) | (keyboard_?(keyboard_->capabilities()&kb):0);
    }
    bool isOpen() const override { return mouse_&&mouse_->isOpen(); }
    std::string lastError() const override { return mouse_?mouse_->lastError():"Mouse endpoint unavailable"; }
    bool move(int x,int y) override { return isOpen()&&mouse_->move(x,y); }
    bool button(int b,bool down) override { return isOpen()&&mouse_->button(b,down); }
    bool leftDown() override { return button(1,true); } bool leftUp() override { return button(1,false); }
    bool rightDown() override { return button(2,true); } bool rightUp() override { return button(2,false); }
    bool middleDown() override { return button(3,true); } bool middleUp() override { return button(3,false); }
    bool wheel(int d) override { return isOpen()&&mouse_->wheel(d); }
    bool tapKey(int k,int ms,int mod) override { return keyboard_&&keyboard_->isOpen()&&keyboard_->tapKey(k,ms,mod); }
    bool keyDown(int k) override { return keyboard_&&keyboard_->isOpen()&&keyboard_->keyDown(k); }
    bool keyUp(int k) override { return keyboard_&&keyboard_->isOpen()&&keyboard_->keyUp(k); }
    bool maskRealKeyboard(int ms) override { return keyboard_&&keyboard_->isOpen()&&keyboard_->maskRealKeyboard(ms); }
    bool keyboardMaskExpires() const override { return !keyboard_||keyboard_->keyboardMaskExpires(); }
    int physicalButtonPressed(int b) const override { return isOpen()?mouse_->physicalButtonPressed(b):-1; }
    int physicalKeyPressed(int k) const override { return keyboard_&&keyboard_->isOpen()?keyboard_->physicalKeyPressed(k):-1; }
    bool maskPhysicalButton(int b,bool on) override { return isOpen()&&mouse_->maskPhysicalButton(b,on); }
    bool maskPhysicalKey(int k,bool on) override { return keyboard_&&keyboard_->isOpen()&&keyboard_->maskPhysicalKey(k,on); }
    bool maskPhysicalAxis(int a,bool on) override { return isOpen()&&mouse_->maskPhysicalAxis(a,on); }
    void cancelMove() override { if(mouse_)mouse_->cancelMove(); }
    bool directSend() const override { return mouse_&&mouse_->directSend(); }
};
}
