#include "lua/lua_engine.h"
#include "lua/logitech_keys.h"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <thread>
#include <tuple>
using namespace lua_scripts;
void require(bool value,const char* message){if(!value){std::cerr<<"FAIL "<<message<<'\n';std::exit(1);}}
template<class F>void until(F condition){const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(3);while(!condition()&&std::chrono::steady_clock::now()<end)std::this_thread::sleep_for(std::chrono::milliseconds(1));require(condition(),"timed condition");}
int main(){
    require(Engine::check("local x <const> = 1").size()>0,"uses Lua 5.1 syntax");
    require(Engine::check("function OnEvent(e,a) local x=unpack({1,2}); end").empty(),"valid Lua 5.1 syntax");
    require(logitechKey("a")==4&&logitechKey("1")==30&&logitechKey("rctrl")==228&&logitechScanKey(30)==4,"key names and PC scan codes map to HID");
    require(deviceMouseButton(2)==3&&deviceMouseButton(3)==2,"Logitech middle/right mapping");
    Engine engine;Host host;std::mutex mutex;std::vector<std::tuple<Output,int,int>> writes;std::atomic<int> macroCalls=0;std::atomic<bool> right=true;
    host.output=[&](Output kind,int a,int b){std::lock_guard lock(mutex);writes.emplace_back(kind,a,b);return true;};
    host.pressed=[&](bool keyboard,int code){return keyboard?code==228:code==3&&right.load();};
    host.keyLock=[](int code){return code==57;};host.position=[] {return std::pair<int,int>{1000,2000};};host.macro=[&](const auto&,bool){++macroCalls;return true;};
    engine.start(R"(function OnEvent(event,arg,family)
        if event=="PROFILE_ACTIVATED" then
            assert(_VERSION=="Lua 5.1" and table.maxn({[7]=1})==7)
            assert(io==nil and package==nil and debug==nil)
            assert(IsModifierPressed("ctrl") and IsKeyLockOn("capslock"))
            local x,y=GetMousePosition();assert(x==1000 and y==2000)
            assert(GetRunningTime()>=0 and #GetDate("%Y")==4)
            SetMKeyState(2);assert(GetMKeyState()==2)
            PressAndReleaseKey("lctrl",30);PressAndReleaseMouseButton(3)
            MoveMouseRelative(3,-2);MoveMouseWheel(1);PlayMacro("demo")
            EnablePrimaryMouseButtonEvents(true)
            OutputLogMessage("ready %d\n",7)
        elseif event=="MOUSE_BUTTON_PRESSED" then
            assert(family=="mouse");PressKey("a");Sleep(30000);ReleaseKey("a")
        end
    end)",host);
    until([&]{return !engine.status().log.empty();});require(engine.status().running&&macroCalls==1,"profile activation and standard functions");
    engine.mouseEvent(1,true);until([&]{std::lock_guard lock(mutex);return !writes.empty()&&std::get<0>(writes.back())==Output::Key&&std::get<1>(writes.back())==4&&std::get<2>(writes.back())==1;});
    auto start=std::chrono::steady_clock::now();engine.stop();
    require(std::chrono::steady_clock::now()-start<std::chrono::milliseconds(150),"Sleep is interrupted promptly");
    {std::lock_guard lock(mutex);require(std::get<0>(writes.back())==Output::Key&&std::get<1>(writes.back())==4&&std::get<2>(writes.back())==0,"stop releases held key");}
    engine.start("function OnEvent(e,a) if e=='PROFILE_ACTIVATED' then PressKey('w'); while true do end end end",host);
    std::this_thread::sleep_for(std::chrono::milliseconds(30));start=std::chrono::steady_clock::now();engine.stop();
    require(std::chrono::steady_clock::now()-start<std::chrono::milliseconds(150),"infinite Lua loop remains stoppable");
    engine.start("function OnEvent(e,a) if e=='PROFILE_ACTIVATED' then PressKey('s'); error('expected failure') end end",host);
    until([&]{return !engine.status().running;});require(engine.status().message.find("expected failure")!=std::string::npos,"script errors are visible");
    {std::lock_guard lock(mutex);require(std::get<1>(writes.back())==22&&std::get<2>(writes.back())==0,"error releases held key");}
    engine.start("function OnEvent(e,a) if e=='PROFILE_ACTIVATED' then local x=string.rep('x',100000000) end end",host);
    until([&]{return !engine.status().running;});require(engine.status().message.find("memory")!=std::string::npos,"script memory is bounded");engine.stop();
    std::cout<<"PASS Lua 5.1, Logitech keys/buttons/events/APIs, macro routing, syntax/runtime errors, memory bound, stop during Sleep/infinite loops and held-key cleanup\n";
}
