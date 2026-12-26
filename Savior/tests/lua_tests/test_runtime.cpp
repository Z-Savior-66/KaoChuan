#include "lua/lua_runtime.h"
#include "config/config.h"
#include "runtime/config_snapshot.h"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <map>
#include <mutex>
#include <thread>
std::mutex testMutex;std::shared_ptr<Config> current=std::make_shared<Config>();std::map<std::string,bool> keys;
std::atomic<int> activations=0;std::atomic<bool> held=false;
namespace runtime_config {std::shared_ptr<const Config> read(){std::lock_guard lock(testMutex);return current;}}
bool isAnyKeyPressed(const std::vector<std::string>& names){std::lock_guard lock(testMutex);for(const auto& name:names)if(keys[name])return true;return false;}
bool isKeyboardKeyPressedOnDevice(const std::string& key){return isAnyKeyPressed({key});}
bool isMouseButtonPressedOnDevice(int button){return button==2&&isAnyKeyPressed({"RightMouseButton"});}
namespace macros {
bool scriptOutput(lua_scripts::Output kind,int code,int value){if(kind==lua_scripts::Output::Wheel)++activations;if(kind==lua_scripts::Output::Key&&code==4)held=value!=0;return true;}
bool scriptMacro(const std::string&,bool){return true;}
void releaseScriptInputs(){held=false;}
}
void require(bool value,const char* text){if(!value){std::cerr<<"FAIL "<<text<<'\n';std::exit(1);}}
template<class F>void publish(F edit){std::lock_guard lock(testMutex);auto next=std::make_shared<Config>(*current);edit(*next);current=std::move(next);}
void press(const std::string& key,bool down){std::lock_guard lock(testMutex);keys[key]=down;}
template<class F>void until(F condition){const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(2);while(!condition()&&std::chrono::steady_clock::now()<end){lua_scripts::tick();std::this_thread::sleep_for(std::chrono::milliseconds(1));}require(condition(),"runtime timed condition");}
int main(){
    lua_scripts::tick();require(!lua_scripts::status().running,"Lua disabled by default");
    publish([](Config& cfg){cfg.lua_enabled=true;cfg.lua_script=R"(EnablePrimaryMouseButtonEvents(true)
    function OnEvent(e,a)
        if e=='PROFILE_ACTIVATED' then MoveMouseWheel(1)
        elseif e=='MOUSE_BUTTON_PRESSED' and a==3 then PressKey('a');Sleep(30000);ReleaseKey('a') end
    end)";});
    until([]{return activations==1;});lua_scripts::tick();press("RightMouseButton",true);until([]{return held.load();});
    press("F12",true);const auto start=std::chrono::steady_clock::now();lua_scripts::tick();require(!held&&!lua_scripts::status().running,"physical stop releases output");
    require(std::chrono::steady_clock::now()-start<std::chrono::milliseconds(150),"physical stop is prompt");press("F12",false);press("RightMouseButton",false);
    for(int i=0;i<10;++i)lua_scripts::tick();require(activations==1&&!lua_scripts::status().running,"stop latch prevents immediate automatic restart");
    lua_scripts::restart();until([]{return activations==2;});
    publish([](Config& cfg){cfg.crosshair_min_pixel_count=19;});for(int i=0;i<20;++i)lua_scripts::tick();require(activations==2,"unrelated tuning does not restart Lua");
    lua_scripts::pause();require(!lua_scripts::status().running,"device pause stops Lua");for(int i=0;i<10;++i)lua_scripts::tick();require(activations==2,"device pause suppresses restart");
    lua_scripts::resume();until([]{return activations==3;});
    publish([](Config& cfg){cfg.input_method="DHZBOX_MINI";});until([]{return activations==4;});
    publish([](Config& cfg){cfg.lua_enabled=false;});lua_scripts::tick();require(!lua_scripts::status().running&&!held,"configuration disable stops and releases Lua");
    publish([](Config& cfg){cfg.lua_enabled=true;cfg.lua_active_script="a";cfg.lua_scripts={
        {"a","A",R"(EnablePrimaryMouseButtonEvents(true)
        function OnEvent(e,a)
            if e=='PROFILE_ACTIVATED' then MoveMouseWheel(1)
            elseif e=='MOUSE_BUTTON_PRESSED' and a==3 then PressKey('a');Sleep(30000) end
        end)"},
        {"b","B","function OnEvent(e,a) if e=='PROFILE_ACTIVATED' then MoveMouseWheel(1) end end"}};});
    until([]{return activations==5;});press("RightMouseButton",true);until([]{return held.load();});
    publish([](Config& cfg){cfg.lua_active_script="b";});until([]{return activations==6;});
    require(!held&&lua_scripts::status().running,"switching library script stops old script and releases held keys before new script runs");
    publish([](Config& cfg){cfg.lua_enabled=false;});lua_scripts::tick();press("RightMouseButton",false);
    require(!lua_scripts::status().running&&!held,"only one selected library script can remain active");
    lua_scripts::stop();std::cout<<"PASS Lua runtime configuration, physical event routing, F12 latch, unrelated tuning, reconnect pause/resume and disable cleanup\n";
}
