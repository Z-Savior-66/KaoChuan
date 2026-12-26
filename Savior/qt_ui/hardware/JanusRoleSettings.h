#pragma once
#include "config/ConfigManager.h"
#include "config/config_bridge.h"
#include "../../src/config/config.h"
#include <mutex>
extern Config config;
extern std::recursive_mutex configMutex;
// Keep the existing primary ConfigManager mirror and a distinct persisted secondary board.
class JanusRoleSettings {
public:
    bool secondary=false;
    int janusPassMode() const { if(!secondary)return ConfigManager::instance().janusPassMode();std::lock_guard lock(configMutex);return config.secondary_box.janus_pass_mode; }
    void setJanusPassMode(int value) { if(!secondary){ConfigManager::instance().setJanusPassMode(value);return;}{std::lock_guard lock(configMutex);config.secondary_box.janus_pass_mode=value;}ConfigBridge::instance().markDirty(); }
    int janusMode() const { if(!secondary)return ConfigManager::instance().janusMode();std::lock_guard lock(configMutex);return config.secondary_box.janus_mode; }
    void setJanusMode(int value) { if(!secondary){ConfigManager::instance().setJanusMode(value);return;}{std::lock_guard lock(configMutex);config.secondary_box.janus_mode=value;}ConfigBridge::instance().markDirty(); }
    int janusModeHotkey() const { if(!secondary)return ConfigManager::instance().janusModeHotkey();std::lock_guard lock(configMutex);return config.secondary_box.janus_mode_hotkey; }
    void setJanusModeHotkey(int value) { if(!secondary){ConfigManager::instance().setJanusModeHotkey(value);return;}{std::lock_guard lock(configMutex);config.secondary_box.janus_mode_hotkey=value;}ConfigBridge::instance().markDirty(); }
    bool janusPauseAimWhenSwapped() const { if(!secondary)return ConfigManager::instance().janusPauseAimWhenSwapped();std::lock_guard lock(configMutex);return config.secondary_box.janus_pause_aim_when_swapped; }
    void setJanusPauseAimWhenSwapped(bool value) { if(!secondary){ConfigManager::instance().setJanusPauseAimWhenSwapped(value);return;}{std::lock_guard lock(configMutex);config.secondary_box.janus_pause_aim_when_swapped=value;}ConfigBridge::instance().markDirty(); }
    int janusRate() const { if(!secondary)return ConfigManager::instance().janusRate();std::lock_guard lock(configMutex);return config.secondary_box.janus_rate; }
    void setJanusRate(int value) { if(!secondary){ConfigManager::instance().setJanusRate(value);return;}{std::lock_guard lock(configMutex);config.secondary_box.janus_rate=value;}ConfigBridge::instance().markDirty(); }
    bool janusSmooth() const { if(!secondary)return ConfigManager::instance().janusSmooth();std::lock_guard lock(configMutex);return config.secondary_box.janus_smooth; }
    void setJanusSmooth(bool value) { if(!secondary){ConfigManager::instance().setJanusSmooth(value);return;}{std::lock_guard lock(configMutex);config.secondary_box.janus_smooth=value;}ConfigBridge::instance().markDirty(); }
    int janusSmoothSteps() const { if(!secondary)return ConfigManager::instance().janusSmoothSteps();std::lock_guard lock(configMutex);return config.secondary_box.janus_smooth_steps; }
    void setJanusSmoothSteps(int value) { if(!secondary){ConfigManager::instance().setJanusSmoothSteps(value);return;}{std::lock_guard lock(configMutex);config.secondary_box.janus_smooth_steps=value;}ConfigBridge::instance().markDirty(); }
    int janusSmoothMaxstep() const { if(!secondary)return ConfigManager::instance().janusSmoothMaxstep();std::lock_guard lock(configMutex);return config.secondary_box.janus_smooth_maxstep; }
    void setJanusSmoothMaxstep(int value) { if(!secondary){ConfigManager::instance().setJanusSmoothMaxstep(value);return;}{std::lock_guard lock(configMutex);config.secondary_box.janus_smooth_maxstep=value;}ConfigBridge::instance().markDirty(); }
    bool janusIdentityClone() const { if(!secondary)return ConfigManager::instance().janusIdentityClone();std::lock_guard lock(configMutex);return config.secondary_box.janus_identity_clone; }
    void setJanusIdentityClone(bool value) { if(!secondary){ConfigManager::instance().setJanusIdentityClone(value);return;}{std::lock_guard lock(configMutex);config.secondary_box.janus_identity_clone=value;}ConfigBridge::instance().markDirty(); }
    int janusInjectTimeoutMs() const { if(!secondary)return ConfigManager::instance().janusInjectTimeoutMs();std::lock_guard lock(configMutex);return config.secondary_box.janus_inject_timeout_ms; }
    void setJanusInjectTimeoutMs(int value) { if(!secondary){ConfigManager::instance().setJanusInjectTimeoutMs(value);return;}{std::lock_guard lock(configMutex);config.secondary_box.janus_inject_timeout_ms=value;}ConfigBridge::instance().markDirty(); }
    int janusKbdHoldMs() const { if(!secondary)return ConfigManager::instance().janusKbdHoldMs();std::lock_guard lock(configMutex);return config.secondary_box.janus_kbd_hold_ms; }
    void setJanusKbdHoldMs(int value) { if(!secondary){ConfigManager::instance().setJanusKbdHoldMs(value);return;}{std::lock_guard lock(configMutex);config.secondary_box.janus_kbd_hold_ms=value;}ConfigBridge::instance().markDirty(); }
    bool janusApplyOnConnect() const { if(!secondary)return ConfigManager::instance().janusApplyOnConnect();std::lock_guard lock(configMutex);return config.secondary_box.janus_apply_on_connect; }
    void setJanusApplyOnConnect(bool value) { if(!secondary){ConfigManager::instance().setJanusApplyOnConnect(value);return;}{std::lock_guard lock(configMutex);config.secondary_box.janus_apply_on_connect=value;}ConfigBridge::instance().markDirty(); }
    QString janusGamepadConfig() const {if(!secondary)return ConfigManager::instance().janusGamepadConfig();std::lock_guard lock(configMutex);return QString::fromStdString(config.secondary_box.janus_gamepad_config);}
    void setJanusGamepadConfig(const QString& value){if(!secondary){ConfigManager::instance().setJanusGamepadConfig(value);return;}{std::lock_guard lock(configMutex);config.secondary_box.janus_gamepad_config=value.toStdString();}ConfigBridge::instance().markDirty();}
};
