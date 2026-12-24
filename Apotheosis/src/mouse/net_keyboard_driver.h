#pragma once
#include "mouse_driver.h"
namespace mouse_driver {
// Independent NET keyboard session; does not use the legacy client's global socket/report.
class NetKeyboardDriver final:public IDriver {
    struct State;std::unique_ptr<State> s;
public:
    NetKeyboardDriver(const std::string& ip,unsigned port,const std::string& uuid,unsigned monitorPort);
    ~NetKeyboardDriver() override;
    const char* name()const override{return "KMBOXNET";}
    uint32_t capabilities()const override;
    bool isOpen()const override;
    std::string lastError()const override;
    bool move(int,int)override{return false;}
    bool leftDown()override{return false;}bool leftUp()override{return false;}
    bool rightDown()override{return false;}bool rightUp()override{return false;}
    bool middleDown()override{return false;}bool middleUp()override{return false;}
    bool keyDown(int)override;bool keyUp(int)override;
    bool tapKey(int,int,int)override;
    bool maskRealKeyboard(int)override;
    bool maskPhysicalKey(int,bool)override;
    bool keyboardMaskExpires()const override{return false;}
    int physicalKeyPressed(int)const override;
};
}
