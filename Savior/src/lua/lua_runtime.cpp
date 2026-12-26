#define WIN32_LEAN_AND_MEAN
#define _WINSOCKAPI_
#include <winsock2.h>
#include <Windows.h>
#include "lua_runtime.h"
#include "logitech_keys.h"
#include "runtime/config_snapshot.h"
#include "config/config.h"
#include "keyboard/keyboard_listener.h"
#include "mouse/windows_driver.h"
#include "macro/macro_engine.h"
#include "macro/macro_config.h"
#include <array>
#include <mutex>
namespace lua_scripts {
namespace {
struct Runtime {
    std::mutex mutex;Engine engine;int pauses=0;
    bool restart=false,enabled=false,initialized=false;
    std::string source,profile,backend,scriptId;
    std::shared_ptr<const Config> seen;
    std::array<bool,6> mouse{};
};
Runtime& runtime(){static Runtime value;return value;}
Host host(){
    Host result;
    result.output=[](Output kind,int a,int b){return macros::scriptOutput(kind,a,b);};
    result.pressed=[](bool keyboard,int code){
        DWORD foreground=0;GetWindowThreadProcessId(GetForegroundWindow(),&foreground);const bool localUi=foreground==GetCurrentProcessId();
        if(keyboard){for(const auto& key:macros::keys())if(key.hid==code)return localUi?isKeyboardKeyPressedOnDevice(key.id):isAnyKeyPressed({key.id});return false;}
        static const char* names[]={"","LeftMouseButton","MiddleMouseButton","RightMouseButton","X1MouseButton","X2MouseButton"};
        return code>=1&&code<=5&&(localUi?isMouseButtonPressedOnDevice(deviceMouseButton(code)):isAnyKeyPressed({names[code]}));
    };
    result.keyLock=[](int hid){const int vk=hid==57?VK_CAPITAL:hid==83?VK_NUMLOCK:VK_SCROLL;return (GetKeyState(vk)&1)!=0;};
    result.position=[] {
        const auto cfg=runtime_config::read();POINT cursor{};
        if(!cfg||cfg->input_method!="WINDOWS"||!GetCursorPos(&cursor))return std::pair<int,int>{-1,-1};
        return std::pair<int,int>{int(std::clamp(cursor.x/double(std::max(1,GetSystemMetrics(SM_CXSCREEN)-1)),0.,1.)*65535),
                                  int(std::clamp(cursor.y/double(std::max(1,GetSystemMetrics(SM_CYSCREEN)-1)),0.,1.)*65535)};
    };
    result.macro=[](const std::string& name,bool abort){return macros::scriptMacro(name,abort);};
    return result;
}
}
void tick(){
    const auto cfg=runtime_config::read();if(!cfg)return;
    auto& state=runtime();std::lock_guard lock(state.mutex);if(state.pauses)return;
    if(!cfg->lua_enabled&&!state.enabled&&!state.restart){state.seen=cfg;return;}
    const bool stopKey=isAnyKeyPressed({cfg->lua_stop_key.empty()?"F12":cfg->lua_stop_key});
    const auto& source=selectedSource(cfg->lua_scripts,cfg->lua_active_script,cfg->lua_script);
    const bool changed=state.seen!=cfg&&(state.scriptId!=cfg->lua_active_script||state.source!=source||state.enabled!=cfg->lua_enabled||state.profile!=cfg->configPath()||state.backend!=cfg->input_method);
    state.seen=cfg;
    if(changed||state.restart){
        state.engine.stop();state.source=source;state.scriptId=cfg->lua_active_script;state.enabled=cfg->lua_enabled;state.profile=cfg->configPath();state.backend=cfg->input_method;
        if(state.enabled&&!stopKey)state.engine.start(state.source,host());state.restart=false;state.initialized=false;
    }
    if(stopKey){state.engine.stop();return;}
    if(!state.engine.active())return;
    const auto input=host();
    for(int button=1;button<=5;++button){
        const bool down=input.pressed(false,button);
        if(state.initialized&&down!=state.mouse[button])state.engine.mouseEvent(button,down);
        state.mouse[button]=down;
    }
    state.initialized=true;
}
void restart(){auto& state=runtime();std::lock_guard lock(state.mutex);state.restart=true;}
void stop(){auto& state=runtime();std::lock_guard lock(state.mutex);state.engine.stop();state.restart=false;macros::releaseScriptInputs();}
void pause(){auto& state=runtime();std::lock_guard lock(state.mutex);++state.pauses;state.engine.stop();}
void resume(){auto& state=runtime();std::lock_guard lock(state.mutex);if(state.pauses>0)--state.pauses;if(!state.pauses)state.restart=state.enabled;}
Status status(){return runtime().engine.status();}
}
