#include "keyboard/hotkey_selection.h"
#include "macro/rule_executor.h"
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <memory>
static bool localDown=false,driverOpen=true;
static int hardwareDown=0;
namespace mouse_driver {
struct IDriver {
    bool shooting_active=false,zooming_active=false,middle_active=false,side1_active=false,side2_active=false;
    bool isOpen()const{return driverOpen;}
    int physicalButtonPressed(int)const{return hardwareDown;}
    int monitorMouseLeft()const{return hardwareDown;}
    int monitorMouseRight()const{return hardwareDown;}
    int monitorMouseMiddle()const{return hardwareDown;}
    int monitorMouseSide1()const{return hardwareDown;}
    int monitorMouseSide2()const{return hardwareDown;}
};
struct JanusDriver:IDriver{};
bool windowsPhysicalKeyPressed(int){return localDown;}
}
static auto makcuSerial=std::make_shared<mouse_driver::IDriver>();
static auto makcuNewSerial=std::make_shared<mouse_driver::IDriver>();
static auto kmboxNetSerial=std::make_shared<mouse_driver::IDriver>();
static auto cpboxDriver=std::make_shared<mouse_driver::IDriver>();
static auto dhzboxDriver=std::make_shared<mouse_driver::IDriver>();
static auto ferrumDriver=std::make_shared<mouse_driver::IDriver>();
static auto catDriver=std::make_shared<mouse_driver::IDriver>();
static auto pnaDriver=std::make_shared<mouse_driver::IDriver>();
static auto oliverBoxDriver=std::make_shared<mouse_driver::IDriver>();
static auto janusDriver=std::make_shared<mouse_driver::JanusDriver>();
struct InputConfig{std::string input_method;};
static auto settings=std::make_shared<InputConfig>();
namespace runtime_config {auto read(){return settings;}}
namespace KeyCodes {int getKeyCode(const std::string& id){return gamepad_keys::index(id)>=0?-1:1;}}
static std::mutex inputDeviceMutex;
bool wheelKeyPulse(const std::string&){return localDown;}
int keyboardHidUsage(const std::string& key){return key=="A"?4:0;}
int deviceKeyboardState(const std::string&,int){return hardwareDown;}
static int gamepadState=0;
int deviceGamepadState(const InputConfig&,unsigned){return gamepadState;}
#include "sampler.inc"
namespace macros {
struct {std::set<std::pair<bool,int>> held;} job;
struct {bool active=false,keyboard=false;int code=0;} flash;
#include "macro_sampler.inc"
}

#define CHECK(x) do{if(!(x)){std::fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x);std::exit(1);}}while(0)
void physical(int state){hardwareDown=state;const bool b=state>0;
    makcuSerial->shooting_active=makcuSerial->zooming_active=makcuSerial->middle_active=makcuSerial->side1_active=makcuSerial->side2_active=b;}
int main(){
    unsigned cases=0;
    for(const auto* backend:{"MAKCU","MAKCUNEW","KMBOXNET","FERRUM","CAT","CPBOX","PNA","DHZBOX_MINI","JANUS"}){
        settings->input_method=backend;
        for(const auto* key:{"LeftMouseButton","RightMouseButton","MiddleMouseButton","X1MouseButton","X2MouseButton"}){
            driverOpen=true;physical(0);localDown=true;CHECK(!isAnyKeyPressed({key}));
            physical(-1);CHECK(!isAnyKeyPressed({key}));
            physical(1);localDown=false;CHECK(isAnyKeyPressed({key}));
            driverOpen=false;localDown=true;CHECK(!isAnyKeyPressed({key}));cases+=4;
        }
        driverOpen=true;physical(0);localDown=true;CHECK(isAnyKeyPressed({"A"}));
        CHECK(!isAnyKeyPressed({"WheelUp"}));
        physical(1);localDown=false;CHECK(isAnyKeyPressed({"A"}));
        CHECK(isAnyKeyPressed({"None"}));CHECK(isAnyKeyPressed({}));
        std::printf("PASS %s: local click isolated; remote click, keyboard and continuous mode work\n",backend);
    }
    settings->input_method="FERRUM";physical(0);localDown=true;
    HotkeyProfile h;h.group="test";h.keys={"LeftMouseButton"};
    CHECK(selectActiveHotkeyIndex({h},"test",isAnyKeyPressed)==-1);
    physical(1);CHECK(selectActiveHotkeyIndex({h},"test",isAnyKeyPressed)==0);
    settings->input_method="WINDOWS";physical(0);localDown=true;CHECK(isAnyKeyPressed({"RightMouseButton"}));
    CHECK(isAnyKeyPressed({"WheelUp"}));
    localDown=false;physical(1);CHECK(!isAnyKeyPressed({"RightMouseButton"}));
    settings->input_method="OLIVERBOX";physical(0);localDown=true;
    CHECK(!isAnyKeyPressed({"RightMouseButton"})&&!isAllKeysPressed({"RightMouseButton","A"}));
    CHECK(!macros::pressed("RightMouseButton")&&!isAnyKeyPressed({"WheelUp"}));
    CHECK(!isAnyKeyPressed({"A"}));
    localDown=false;physical(1);
    CHECK(isAnyKeyPressed({"RightMouseButton"})&&isAnyKeyPressed({"A"}));
    CHECK(isAllKeysPressed({"RightMouseButton","A"})&&macros::pressed("RightMouseButton"));
    physical(-1);localDown=true;
    CHECK(!isAnyKeyPressed({"RightMouseButton"})&&!isAnyKeyPressed({"A"}));
    CHECK(!isAllKeysPressed({"RightMouseButton","A"}));
    CHECK(isAnyKeyPressed({"None"})&&isAnyKeyPressed({}));
    physical(1);driverOpen=false;
    CHECK(!isAnyKeyPressed({"RightMouseButton"}));driverOpen=true;
    puts("PASS OLIVERBOX: physical D/E inputs, chord, macro gate, unavailable-state release and local-input isolation");
    settings->input_method="JANUS";driverOpen=true;physical(0);localDown=false;gamepadState=1;
    CHECK(isAnyKeyPressed({"GamepadRT"}));CHECK(macros::pressed("GamepadRT"));
    HotkeyProfile pad;pad.group="pad";pad.keys={"GamepadRT"};CHECK(selectActiveHotkeyIndex({pad},"pad",isAnyKeyPressed)==0);
    unsigned downs=0,ups=0;macros::RuleHost host;host.acquire=[] {return true;};host.release=[](bool){};
    host.button=[&](bool keyboard,int code,bool down){CHECK(keyboard&&code==30);if(down)downs++;else ups++;return true;};
    macros::Program p;p.id="padmacro";p.enabled=true;p.trigger="GamepadRT";macros::Action action;action.type=macros::ActionType::KeyPress;action.key="Key1";action.a=action.b=10;p.actions={action};
    macros::RuleExecutor executor(host);executor.configure({p});macros::RuleSnapshot snapshot;snapshot.now=1000;executor.tick(snapshot);
    if(macros::pressed("GamepadRT"))snapshot.keys.insert("GamepadRT");snapshot.deviceKeys=snapshot.keys;snapshot.now=1010;executor.tick(snapshot);
    snapshot.now=1030;executor.tick(snapshot);CHECK(downs==1&&ups==1);snapshot.now=1040;executor.tick(snapshot);CHECK(downs==1);
    gamepadState=0;CHECK(!macros::pressed("GamepadRT"));snapshot.keys.clear();snapshot.deviceKeys.clear();snapshot.now=1050;executor.tick(snapshot);
    gamepadState=1;if(macros::pressed("GamepadRT"))snapshot.keys.insert("GamepadRT");snapshot.deviceKeys=snapshot.keys;snapshot.now=1060;executor.tick(snapshot);CHECK(downs==2);
    executor.stop();CHECK(ups==2);puts("PASS: production gamepad input sampler -> macro key gate -> real rule executor; hotkey selection, hold deduplication, release and re-trigger (mock output)");
    std::printf("PASS %u mouse routing cases plus real hotkey selection and Windows mode; mocked reads, no input sent\n",cases);
}
