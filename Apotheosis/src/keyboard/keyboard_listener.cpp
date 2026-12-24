#define WIN32_LEAN_AND_MEAN
#define _WINSOCKAPI_
#include <winsock2.h>
#include <Windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <utility>

#include "capture.h"
#include "config.h"
#include "keyboard_listener.h"
#include "runtime/prediction_scope.h"
#include "runtime/optic_recognition.h"
#include "hotkey_selection.h"
#include "runtime/aim_loop.h"
#include "runtime/latest_control_worker.h"
#include "keycodes.h"
#include "Makcu.h"
#include "MakcuNew.h"
#include "kmboxNetConnection.h"
#include "mouse.h"
#include "runtime/active_hotkey.h"
#include "Apotheosis.h"
#include "runtime/config_snapshot.h"
#include "runtime/ff_calibration_session.h"
#include "runtime/sched_boost.h"
#include "macro/macro_engine.h"
#include "lua/lua_runtime.h"
#include "macro/macro_config.h"
#include "mouse/windows_driver.h"
#include "mouse/cpbox_driver.h"
// ★ 必须包含完整定义：Apotheosis.h 只前置声明了 JanusDriver，
//   而 static_pointer_cast 需要完整类型（缺了就是"用了不完整类型"的编译错）。
#include "mouse/janus_driver.h"

extern std::atomic<bool> shouldExit;
extern std::atomic<bool> aiming;

namespace
{

// 滚轮不是一个能“按住”的键：滚一格算一次触发，用一个短窗口表示“刚滚过”。
// 只有本机低层钩子能看到滚轮（被控端盒子不上报物理滚轮），所以滚轮热键在
// input_method = WINDOWS 时才有效；硬件模式隔离本机鼠标输入。
bool wheelKeyPulse(const std::string& key)
{
    constexpr int64_t kPulseMs = 80;
    static std::atomic<uint64_t> seenUp{0}, seenDown{0};
    static std::atomic<int64_t> lastUp{0}, lastDown{0};
    const bool up = key == "WheelUp";
    auto& seen = up ? seenUp : seenDown;
    auto& stamp = up ? lastUp : lastDown;
    const auto count = static_cast<uint64_t>(mouse_driver::windowsWheelCounter(up));
    const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    if (count != seen.load(std::memory_order_relaxed)) {
        seen.store(count, std::memory_order_relaxed);
        stamp.store(now, std::memory_order_relaxed);
    }
    const auto at = stamp.load(std::memory_order_relaxed);
    return at > 0 && now - at <= kPulseMs;
}

int keyboardHidUsage(const std::string& key)
{
    return macros::hidKey(key);
}

int deviceKeyboardState(const std::string& backend, int hid)
{
    if(runtime_config::read()->secondary_box.enabled)
        return secondaryInputDriver&&secondaryInputDriver->isOpen()?secondaryInputDriver->physicalKeyPressed(hid):-1;
    if (backend == "KMBOXNET" && kmboxNetSerial && kmboxNetSerial->isOpen())
        return kmboxNetSerial->monitorKeyboard(static_cast<short>(hid));
    // ★ JANUS 也要在这里 —— 它的真实键盘状态由板子主动推送进本地缓存
    //   (ASYNC_KEY)，读法是零 I/O。漏掉的话 JANUS 方式下所有键盘热键失效。
    const auto driver = backend == "FERRUM" ? ferrumDriver : backend == "CAT" ? catDriver :
                        backend == "OLIVERBOX" ? oliverBoxDriver :
                        backend == "PNA" ? pnaDriver : backend == "DHZBOX_MINI" ? dhzboxDriver :
                        backend == "JANUS" ?
                            std::static_pointer_cast<mouse_driver::IDriver>(janusDriver) : nullptr;
    return driver && driver->isOpen() ? driver->physicalKeyPressed(hid) : -1;
}

int deviceGamepadState(const Config& cfg,unsigned index){
    const auto primary=cfg.input_method=="JANUS"?janusDriver:nullptr;
    const auto secondary=cfg.secondary_box.enabled&&cfg.secondary_box.method=="JANUS"?
        std::dynamic_pointer_cast<mouse_driver::JanusDriver>(secondaryInputDriver):nullptr;
    const int a=primary&&primary->isOpen()?primary->connection()->realGamepadPressed(index):-1;
    const int b=secondary&&secondary->isOpen()?secondary->connection()->realGamepadPressed(index):-1;
    return std::max(a,b);
}

}

bool isKeyboardKeyPressedOnDevice(const std::string& key)
{
    if(const int index=gamepad_keys::index(key);index>=0){const auto cfg=runtime_config::read();if(!cfg)return false;std::lock_guard lock(inputDeviceMutex);return deviceGamepadState(*cfg,index)>0;}
    const int hid = keyboardHidUsage(key);
    if (hid <= 0 || hid >= 256) return false;
    const auto cfg = runtime_config::read();
    if (!cfg) return false;
    std::lock_guard<std::mutex> deviceLock(inputDeviceMutex);
    return deviceKeyboardState(cfg->input_method, hid) > 0;
}

namespace {
// Called with inputDeviceMutex held. Unknown/disconnected is never a local click.
bool deviceMousePressed(const std::string& backend,int button){
    if(button<1||button>5)return false;
    if(backend=="MAKCU"&&makcuSerial&&makcuSerial->isOpen()){
        if(button==1)return makcuSerial->shooting_active;if(button==2)return makcuSerial->zooming_active;
        if(button==3)return makcuSerial->middle_active;if(button==4)return makcuSerial->side1_active;return makcuSerial->side2_active;
    }
    if(backend=="MAKCUNEW")return makcuNewSerial&&makcuNewSerial->isOpen()&&makcuNewSerial->physicalButtonPressed(button)>0;
    if(backend=="KMBOXNET"&&kmboxNetSerial&&kmboxNetSerial->isOpen()){
        switch(button){case 1:return kmboxNetSerial->monitorMouseLeft()>0;case 2:return kmboxNetSerial->monitorMouseRight()>0;case 3:return kmboxNetSerial->monitorMouseMiddle()>0;case 4:return kmboxNetSerial->monitorMouseSide1()>0;case 5:return kmboxNetSerial->monitorMouseSide2()>0;}
    }
    const auto driver=backend=="OLIVERBOX"?oliverBoxDriver:backend=="FERRUM"?ferrumDriver:backend=="DHZBOX_MINI"?dhzboxDriver:backend=="CAT"?catDriver:backend=="CPBOX"?std::static_pointer_cast<mouse_driver::IDriver>(cpboxDriver):backend=="PNA"?pnaDriver:backend=="JANUS"?std::static_pointer_cast<mouse_driver::IDriver>(janusDriver):nullptr;
    return driver&&driver->isOpen()&&driver->physicalButtonPressed(button)>0;
}
}
bool isMouseButtonPressedOnDevice(int button){
    const auto cfg=runtime_config::read();if(!cfg)return false;
    std::lock_guard lock(inputDeviceMutex);
    return deviceMousePressed(cfg->input_method,button);
}
namespace {
bool sampleKeys(const std::vector<std::string>& keys,bool all){
    const auto cfg=runtime_config::read();if(!cfg)return false;
    std::lock_guard<std::mutex> deviceLock(inputDeviceMutex);
    if(keys.empty())return !all;
    const bool localInput=cfg->input_method=="WINDOWS";
    for(const auto& key:keys){
        const auto held=[&]{
            if(key.empty()||key=="None"||key.find(u8"始终活跃")!=std::string::npos)return !all;
            if(macros::wheelKeyId(key))return !all&&localInput&&wheelKeyPulse(key);
            if(const int index=gamepad_keys::index(key);index>=0)return deviceGamepadState(*cfg,index)>0;
            const int vk=KeyCodes::getKeyCode(key);
            if(localInput)return vk>0&&mouse_driver::windowsPhysicalKeyPressed(vk);
            const int button=key=="LeftMouseButton"?1:key=="RightMouseButton"?2:key=="MiddleMouseButton"?3:key=="X1MouseButton"?4:key=="X2MouseButton"?5:0;
            if(button)return deviceMousePressed(cfg->input_method,button);
            const int hid=keyboardHidUsage(key);
            if(cfg->input_method=="OLIVERBOX")return hid>0&&hid<256&&deviceKeyboardState(cfg->input_method,hid)>0;
            if(hid>0&&hid<0x10000&&deviceKeyboardState(cfg->input_method,hid)>0)return true;
            return vk>0&&mouse_driver::windowsPhysicalKeyPressed(vk);
        }();
        if(all&&!held)return false;if(!all&&held)return true;
    }
    return all;
}
}
bool isAnyKeyPressed(const std::vector<std::string>& keys){return sampleKeys(keys,false);}
bool isAllKeysPressed(const std::vector<std::string>& keys){return sampleKeys(keys,true);}

void keyboardListener()
{
    sched_boost::LiveThreadBoost threadBoost;
    HotkeyActivationSampler activationSampler;
    HotkeyToggleSampler toggleSampler;
    runtime::LatestControlWorker recoilWorker([] {}, [] {
        try { runtime::aim_loop::serviceBallisticOutput(); }
        catch (const std::exception& error) { std::cerr << "[BallisticOutput] " << error.what() << std::endl; }
        catch (...) { std::cerr << "[BallisticOutput] unknown exception" << std::endl; }
    });
    bool calibrationKeyHeld = false;
    while (!shouldExit)
    {
        const auto scheduling = runtime_config::read();
        threadBoost.update(scheduling->use_mmcss,
                           scheduling->mmcss_task_name.c_str());
        int next_active = -1;
        bool pauseAimHotkeys=false;
        if((scheduling->input_method=="JANUS" && scheduling->janus_pause_aim_when_swapped) ||
           (scheduling->secondary_box.enabled && scheduling->secondary_box.method=="JANUS" && scheduling->secondary_box.janus_pause_aim_when_swapped)){
            std::lock_guard<std::mutex> deviceLock(inputDeviceMutex);
            const int layout=janusDriver&&janusDriver->isOpen()?janusDriver->connection()->gamepadLayout():-1;
            const auto secondary=std::dynamic_pointer_cast<mouse_driver::JanusDriver>(secondaryInputDriver);
            const int secondLayout=secondary&&secondary->isOpen()?secondary->connection()->gamepadLayout():-1;
            pauseAimHotkeys=janusAimHotkeysPaused(scheduling->input_method,scheduling->janus_pause_aim_when_swapped,layout) ||
                (scheduling->secondary_box.enabled&&scheduling->secondary_box.method=="JANUS"&&
                 janusAimHotkeysPaused("JANUS",scheduling->secondary_box.janus_pause_aim_when_swapped,secondLayout));
        }
        {
            std::lock_guard<std::recursive_mutex> cfg(configMutex);
            // Read each physical selector once; repeated presses select the
            // whole profile and never toggle its nested legacy parameter set.
            std::vector<std::pair<std::string, bool>> sampled;
            auto pressed = [&](const std::string& key) {
                for (const auto& entry : sampled)
                    if (entry.first == key) return entry.second;
                // 滚轮没有 HID 码，走 isAnyKeyPressed 的滚轮边沿判定。
                const bool down = (gamepad_keys::index(key)>=0 || macros::wheelKeyId(key) || KeyCodes::getKeyCode(key) > 0) &&
                    isAnyKeyPressed({key});
                sampled.emplace_back(key, down);
                return down;
            };
            const bool listen=scheduling->optic_auto_enabled&&scheduling->optic_zoom_listener_enabled;
            const bool switchEnabled=listen&&!scheduling->optic_zoom_key.empty();
            const bool resetEnabled=listen&&!scheduling->optic_zoom_reset_key.empty();
            const bool toggled=toggleSampler.sample(config.hotkeys,config.active_hotkey_group,pressed);
            const bool activated=!pauseAimHotkeys&&activationSampler.sample(config.hotkeys,config.active_hotkey_group,pressed);
            if (toggled || activated) {
                runtime_config::publish();
                if (toggled || activated) runtime::g_hotkey_activation_dirty.store(true);
            }
            next_active = selectActiveHotkeyIndex(
                config.hotkeys, config.active_hotkey_group, isAnyKeyPressed,pauseAimHotkeys);
            const bool boundAds = scheduling->optic_auto_enabled && scheduling->optic_ads_key_enabled;
            const bool adsDown = boundAds && pressed(scheduling->optic_ads_key);
            runtime::optics::zoomKeys(switchEnabled&&pressed(scheduling->optic_zoom_key),
                                      resetEnabled&&pressed(scheduling->optic_zoom_reset_key),switchEnabled,
                                      !boundAds&&(pressed("RightMouseButton")||pressed("GamepadLT")),
                                      {boundAds,boundAds&&scheduling->optic_ads_key_toggle,scheduling->optic_ads_key,adsDown});
            // FF 标定的“标定启动键”走同一条设备读取路径：它在被控端按下，
            // 与窗口焦点无关。这里只数按下沿，界面按 100ms 轮询也不会漏掉
            // 一次短按；未设置时不产生任何设备往返。
            const auto& calibrationKey = scheduling->ff_calibration_key;
            const bool calibrationKeyDown = !calibrationKey.empty() && pressed(calibrationKey);
            if (calibrationKeyDown && !calibrationKeyHeld)
                runtime::g_ffCalibrationKeyTaps.fetch_add(1, std::memory_order_relaxed);
            calibrationKeyHeld = calibrationKeyDown;
        }
        runtime::g_secondary_aim_hotkey_index.store(-1);
        runtime::g_active_hotkey_index.store(next_active);
        aiming.store(next_active >= 0);

        macros::tick();
        lua_scripts::tick();

        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    macros::shutdown();
}
