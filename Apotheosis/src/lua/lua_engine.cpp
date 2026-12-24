#include "lua_engine.h"
#include "logitech_keys.h"
extern "C" {
#include <lua.h>
#include <lauxlib.h>
#include <lualib.h>
}
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <mutex>
#include <set>
#include <thread>

namespace lua_scripts {
using Clock=std::chrono::steady_clock;
namespace {
struct Memory {size_t used=0;};
void* allocate(void* context,void* pointer,size_t oldSize,size_t newSize){
    auto& memory=*static_cast<Memory*>(context);if(!pointer)oldSize=0;
    if(!newSize){std::free(pointer);memory.used-=oldSize;return nullptr;}
    if(newSize>64*1024*1024||memory.used-oldSize>64*1024*1024-newSize)return nullptr;
    void* next=std::realloc(pointer,newSize);if(next)memory.used=memory.used-oldSize+newSize;return next;
}
int key(lua_State* state,int index){return lua_type(state,index)==LUA_TNUMBER?logitechScanKey(int(lua_tointeger(state,index))):logitechKey(luaL_checkstring(state,index));}
enum Api { Sleep,RunningTime,Log,ClearLog,PressKey,ReleaseKey,TapKey,PressMouse,ReleaseMouse,TapMouse,MouseDown,Modifier,KeyLock,Move,Wheel,Absolute,AbsoluteVirtual,Position,PrimaryEvents,Date,MState,SetMState,Play,Abort,Unsupported,SafeLoad };
}
struct Engine::Impl {
    struct Event {std::string name,family;int arg;};
    mutable std::mutex mutex;
    std::recursive_mutex lifecycle;
    std::condition_variable cv;
    std::thread thread;
    std::atomic<bool> stopping{false},primary{false},running{false};
    std::deque<Event> events;
    Status stats;
    Host host;
    Clock::time_point started,slice,deactivateDeadline;
    bool deactivating=false;int mState=1;
    std::set<std::pair<bool,int>> held;
    Memory memory;
    static Impl* self(lua_State* s){lua_getfield(s,LUA_REGISTRYINDEX,"apotheosis.host");auto* p=static_cast<Impl*>(lua_touserdata(s,-1));lua_pop(s,1);return p;}
    void log(std::string value){std::lock_guard lock(mutex);if(value.size()>8192)value.resize(8192);stats.log.push_back(std::move(value));if(stats.log.size()>200)stats.log.erase(stats.log.begin());}
    void message(std::string value){std::lock_guard lock(mutex);stats.message=std::move(value);}
    bool cancelled()const{return stopping.load()&&(!deactivating||Clock::now()>=deactivateDeadline);}
    static void hook(lua_State* s,lua_Debug*){
        auto* p=self(s);if(p->cancelled())luaL_error(s,"Lua stopped");
        const auto now=Clock::now();if(now-p->slice>std::chrono::milliseconds(5)){std::this_thread::sleep_for(std::chrono::milliseconds(1));p->slice=Clock::now();}
    }
    bool wait(int ms){
        bool stop;{std::unique_lock lock(mutex);cv.wait_for(lock,std::chrono::milliseconds(ms),[&]{return stopping.load();});stop=cancelled();}
        slice=Clock::now();return !stop;
    }
    bool output(Output kind,int a,int b){return host.output&&host.output(kind,a,b);}
    bool button(bool keyboard,int code,bool down){
        const auto entry=std::make_pair(keyboard,code);
        if(down&&held.count(entry))return true;if(!down&&!held.count(entry))return true;
        if(down)held.insert(entry);
        const bool ok=output(keyboard?Output::Key:Output::Mouse,code,down);
        if(ok&&!down)held.erase(entry);return ok;
    }
    static int api(lua_State* s){
        auto* p=static_cast<Impl*>(lua_touserdata(s,lua_upvalueindex(1)));
        const int op=int(lua_tointeger(s,lua_upvalueindex(2)));
        if(p->cancelled())return luaL_error(s,"Lua stopped");
        switch(op){
        case Sleep:{const int ms=int(luaL_checkinteger(s,1));if(ms<0||ms>3600000)return luaL_error(s,"Sleep expects 0..3600000 ms");if(!p->wait(ms))return luaL_error(s,"Lua stopped");return 0;}
        case RunningTime:lua_pushnumber(s,std::chrono::duration<double,std::milli>(Clock::now()-p->started).count());return 1;
        case ClearLog:{std::lock_guard lock(p->mutex);p->stats.log.clear();return 0;}
        case Log:{const int n=lua_gettop(s);lua_getglobal(s,"string");lua_getfield(s,-1,"format");lua_remove(s,-2);lua_insert(s,1);lua_call(s,n,1);p->log(luaL_checkstring(s,-1));return 0;}
        case PressKey:case ReleaseKey:case TapKey:{
            const int n=lua_gettop(s);if(!n)return luaL_error(s,"key argument required");
            for(int i=1;i<=n;++i){const int hid=key(s,i);if(!hid)return luaL_error(s,"unsupported Logitech key at argument %d",i);if(!p->button(true,hid,op!=ReleaseKey))return luaL_error(s,"keyboard output failed");}
            if(op==TapKey){if(!p->wait(10))return luaL_error(s,"Lua stopped");for(int i=n;i>=1;--i)if(!p->button(true,key(s,i),false))return luaL_error(s,"keyboard release failed");}return 0;
        }
        case PressMouse:case ReleaseMouse:case TapMouse:{
            const int n=lua_gettop(s);if(!n)return luaL_error(s,"mouse argument required");
            for(int i=1;i<=n;++i){const int button=int(luaL_checkinteger(s,i));if(button<1||button>5)return luaL_error(s,"mouse button must be 1..5");if(!p->button(false,button,op!=ReleaseMouse))return luaL_error(s,"mouse output failed");}
            if(op==TapMouse){if(!p->wait(10))return luaL_error(s,"Lua stopped");for(int i=n;i>=1;--i)if(!p->button(false,int(lua_tointeger(s,i)),false))return luaL_error(s,"mouse release failed");}return 0;
        }
        case MouseDown:{const int button=int(luaL_checkinteger(s,1));if(button<1||button>5)return luaL_error(s,"mouse button must be 1..5");lua_pushboolean(s,p->host.pressed&&p->host.pressed(false,button));return 1;}
        case Modifier:{
            const std::string name=luaL_checkstring(s,1);bool pressed=false;
            const int hid=logitechKey(name);if(hid<224||hid>231)return luaL_error(s,"unsupported modifier");
            if(p->host.pressed){pressed=p->host.pressed(true,hid);if(name=="shift"||name=="ctrl"||name=="control"||name=="alt")pressed=pressed||p->host.pressed(true,hid+4);}
            lua_pushboolean(s,pressed);return 1;
        }
        case KeyLock:{const int hid=key(s,1);if(hid!=57&&hid!=71&&hid!=83)return luaL_error(s,"lock must be capslock, numlock or scrolllock");lua_pushboolean(s,p->host.keyLock&&p->host.keyLock(hid));return 1;}
        case Move:case Absolute:case AbsoluteVirtual:{
            const int x=int(luaL_checkinteger(s,1)),y=int(luaL_checkinteger(s,2));
            if(op==Move&&(std::abs(double(x))>32767||std::abs(double(y))>32767))return luaL_error(s,"relative move must be within -32767..32767");
            if(op!=Move&&(x<0||x>65535||y<0||y>65535))return luaL_error(s,"absolute coordinates must be 0..65535");
            if(!p->output(op==Move?Output::Move:op==Absolute?Output::Absolute:Output::AbsoluteVirtual,x,y))return luaL_error(s,"mouse movement failed or absolute positioning is unavailable on this backend");return 0;
        }
        case Wheel:{const int amount=int(luaL_checkinteger(s,1));if(amount<-127||amount>127)return luaL_error(s,"wheel delta must be -127..127");if(!p->output(Output::Wheel,amount,0))return luaL_error(s,"wheel output failed");return 0;}
        case Position:{const auto position=p->host.position?p->host.position():std::pair<int,int>{-1,-1};if(position.first<0)return luaL_error(s,"cursor position is unavailable on the remote hardware backend");lua_pushinteger(s,position.first);lua_pushinteger(s,position.second);return 2;}
        case PrimaryEvents:p->primary=lua_toboolean(s,1)!=0;return 0;
        case Date:{
            const char* format=luaL_optstring(s,1,"%c");const auto now=std::time(nullptr);std::tm local{};
#ifdef _WIN32
            localtime_s(&local,&now);
#else
            localtime_r(&now,&local);
#endif
            char text[512]{};const size_t n=std::strftime(text,sizeof(text),format,&local);lua_pushlstring(s,text,n);return 1;
        }
        case MState:lua_pushinteger(s,p->mState);return 1;
        case SetMState:{const int state=int(luaL_checkinteger(s,1));if(state<1||state>3)return luaL_error(s,"M state must be 1..3");p->mState=state;return 0;}
        case Play:case Abort:if(!p->host.macro||!p->host.macro(op==Abort?"":luaL_checkstring(s,1),op==Abort))return luaL_error(s,"named macro unavailable");return 0;
        case SafeLoad:{size_t n=0;const char* source=luaL_checklstring(s,1,&n);if(n&&static_cast<unsigned char>(source[0])==27)return luaL_error(s,"binary chunks are not supported");const int code=luaL_loadbuffer(s,source,n,luaL_optstring(s,2,"script"));if(code){lua_pushnil(s);lua_insert(s,-2);return 2;}return 1;}
        default:return luaL_error(s,"this API requires Logitech hardware and is not implemented by the selected host");
        }
    }
    void bind(lua_State* s,const char* name,int op){lua_pushlightuserdata(s,this);lua_pushinteger(s,op);lua_pushcclosure(s,api,2);lua_setglobal(s,name);}
    void libraries(lua_State* s){
        const luaL_Reg libs[]={{"",luaopen_base},{LUA_TABLIBNAME,luaopen_table},{LUA_STRLIBNAME,luaopen_string},{LUA_MATHLIBNAME,luaopen_math},{nullptr,nullptr}};
        for(auto* lib=libs;lib->func;++lib){lua_pushcfunction(s,lib->func);lua_pushstring(s,lib->name);lua_call(s,1,0);}
        for(const char* name:{"dofile","loadfile","load","newproxy"}){lua_pushnil(s);lua_setglobal(s,name);}
        const std::pair<const char*,int> apiNames[]={{"Sleep",Sleep},{"GetRunningTime",RunningTime},{"OutputLogMessage",Log},{"OutputDebugMessage",Log},{"ClearLog",ClearLog},
            {"PressKey",PressKey},{"ReleaseKey",ReleaseKey},{"PressAndReleaseKey",TapKey},{"PressMouseButton",PressMouse},{"ReleaseMouseButton",ReleaseMouse},{"PressAndReleaseMouseButton",TapMouse},
            {"IsMouseButtonPressed",MouseDown},{"IsModifierPressed",Modifier},{"IsKeyLockOn",KeyLock},{"MoveMouseRelative",Move},{"MoveMouseWheel",Wheel},{"MoveMouseTo",Absolute},{"MoveMouseToVirtual",AbsoluteVirtual},{"GetMousePosition",Position},
            {"EnablePrimaryMouseButtonEvents",PrimaryEvents},{"GetDate",Date},{"GetMKeyState",MState},{"SetMKeyState",SetMState},{"PlayMacro",Play},{"AbortMacro",Abort},{"loadstring",SafeLoad},
            {"SetBacklightColor",Unsupported},{"OutputLCDMessage",Unsupported},{"ClearLCD",Unsupported},{"SetMouseDPITable",Unsupported},{"SetMouseDPITableIndex",Unsupported},{"SetMouseSpeed",Unsupported},{"GetMouseSpeed",Unsupported}};
        for(const auto [name,op]:apiNames)bind(s,name,op);
    }
    bool dispatch(lua_State* s,const Event& event){
        lua_getglobal(s,"OnEvent");if(!lua_isfunction(s,-1)){lua_pop(s,1);return true;}
        lua_pushlstring(s,event.name.data(),event.name.size());lua_pushinteger(s,event.arg);lua_pushlstring(s,event.family.data(),event.family.size());
        slice=Clock::now();if(lua_pcall(s,3,0,0)){if(!stopping.load()){message(lua_tostring(s,-1)?lua_tostring(s,-1):"Lua error");log(statsMessage());}lua_pop(s,1);return false;}return true;
    }
    std::string statsMessage(){std::lock_guard lock(mutex);return stats.message;}
    void run(const std::string& source){
        memory={};auto* state=lua_newstate(allocate,&memory);
        if(!state){message("Lua allocation failed");running=false;return;}
        lua_pushlightuserdata(state,this);lua_setfield(state,LUA_REGISTRYINDEX,"apotheosis.host");
        libraries(state);lua_sethook(state,hook,LUA_MASKCOUNT,1000);started=slice=Clock::now();
        bool ok=source.empty()||static_cast<unsigned char>(source[0])!=27;
        if(!ok)message("只支持 Lua 5.1 文本脚本");
        if(ok&&(luaL_loadbuffer(state,source.data(),source.size(),"script")||lua_pcall(state,0,0,0))){if(!stopping.load())message(lua_tostring(state,-1)?lua_tostring(state,-1):"Lua error");lua_settop(state,0);ok=false;}
        if(ok){lua_getglobal(state,"OnEvent");ok=lua_isfunction(state,-1);lua_pop(state,1);if(!ok)message("脚本需要定义 function OnEvent(event, arg, family)");}
        if(ok){message("Lua 5.1 运行中 · 等待事件");ok=dispatch(state,{"PROFILE_ACTIVATED","",0});}
        while(ok&&!stopping.load()){
            Event event;{std::unique_lock lock(mutex);cv.wait(lock,[&]{return stopping.load()||!events.empty();});if(stopping.load())break;event=std::move(events.front());events.pop_front();}
            ok=dispatch(state,event);
        }
        if(ok||stopping.load()){
            deactivating=true;deactivateDeadline=Clock::now()+std::chrono::milliseconds(50);
            dispatch(state,{"PROFILE_DEACTIVATED","",0});deactivating=false;
        }
        for(const auto& [keyboard,code]:held)output(keyboard?Output::Key:Output::Mouse,code,0);
        held.clear();lua_close(state);running=false;if(stopping.load())message("Lua 已停止，已释放脚本持有的按键");
    }
};
Engine::Engine():impl_(std::make_unique<Impl>()){}
Engine::~Engine(){stop();}
void Engine::start(std::string source,Host host){
    std::lock_guard lifecycle(impl_->lifecycle);stop();
    {std::lock_guard lock(impl_->mutex);impl_->events.clear();impl_->stats={};impl_->stats.message="Lua 正在加载";}
    impl_->host=std::move(host);impl_->stopping=false;impl_->primary=false;impl_->deactivating=false;impl_->mState=1;impl_->running=true;
    if(source.size()>1024*1024){impl_->message("脚本超过 1 MiB");impl_->running=false;return;}
    impl_->thread=std::thread([p=impl_.get(),source=std::move(source)]{p->run(source);});
}
void Engine::stop(){std::lock_guard lifecycle(impl_->lifecycle);impl_->stopping=true;impl_->cv.notify_all();if(impl_->thread.joinable())impl_->thread.join();}
void Engine::event(std::string name,int arg,std::string family){
    std::lock_guard lock(impl_->mutex);if(!impl_->running.load())return;
    if(impl_->events.size()>=128){impl_->stats.message="事件积压，脚本已停止";impl_->stopping=true;impl_->cv.notify_all();return;}
    impl_->events.push_back({std::move(name),std::move(family),arg});impl_->cv.notify_all();
}
void Engine::mouseEvent(int button,bool down){if(button==1&&!impl_->primary.load())return;event(down?"MOUSE_BUTTON_PRESSED":"MOUSE_BUTTON_RELEASED",button,"mouse");}
Status Engine::status()const{std::lock_guard lock(impl_->mutex);auto result=impl_->stats;result.running=impl_->running.load();return result;}
bool Engine::active()const{return impl_->running.load();}
std::string Engine::check(const std::string& source){
    if(source.size()>1024*1024)return "脚本超过 1 MiB";
    if(!source.empty()&&static_cast<unsigned char>(source[0])==27)return "只支持 Lua 5.1 文本脚本";
    Memory memory;auto* state=lua_newstate(allocate,&memory);if(!state)return "Lua allocation failed";
    const bool bad=luaL_loadbuffer(state,source.data(),source.size(),"script")!=0;
    const std::string result=bad?(lua_tostring(state,-1)?lua_tostring(state,-1):"Lua error"):"";lua_close(state);return result;
}
}
