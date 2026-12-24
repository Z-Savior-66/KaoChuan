#include "runtime/aim_loop.h"
#include "runtime/optic_recognition.h"
#include "runtime/kx_diagnostics.h"
#include "runtime/inference_geometry.h"
#include "runtime/world_state.h"
#include "depth/depth_worker.h"
#include "macro/macro_engine.h"

#include "control/recovered_aim_controller.h"
#include "control/head_body_fusion.h"
#include "capture/auto_capture.h"

#include "mouse/aim_path.h"
#include "mouse/auto_stop.h"
#include "mouse/am_trigger.h"
#include "mouse/trigger_prearm.h"
#include "mouse/trigger_scope_latch.h"
#include "mouse/trigger_target.h"
#include "mouse/post_shot_target.h"
#include "mouse/trigger_flash_post.h"
#include "mouse/trigger_release.h"
#include "mouse/trigger_output.h"
#include "mouse/trigger_scope.h"

#include "Apotheosis.h"   // 设备指针 (makcuSerial / makcuNewSerial / kmboxNetSerial)
#include "license/LicenseGate.h"
#include "config/config.h"
#include "crosshair/crosshair_runtime.h"
#include "detector/detection_buffer.h"
#include "mouse/mouse.h"
#include "mouse/windows_driver.h"
#include "mouse/cpbox_driver.h"
#include "mouse/janus_driver.h"
#include "mouse/role_driver.h"
#include "runtime/active_hotkey.h"
#include "runtime/ballistic_runtime.h"
#include "runtime/ballistic_live_tracker.h"
#include "runtime/class_crosshair.h"
#include "pages/BloodyLibrary.h"
#include "keyboard/keyboard_listener.h"
#include "mouse/switch31_shot_gate.h"
#include "runtime/aim_path_config.h"
#include "runtime/aim_telemetry.h"
#include "runtime/config_snapshot.h"
#include "runtime/latency_probe.h"
#include "runtime/pid_runtime_state.h"
#include "runtime/ff_calibration_session.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#  include <windows.h>   // GetAsyncKeyState —— 自动急停读物理方向键
#endif

namespace runtime::aim_loop
{

namespace
{

std::mutex g_mtx;
std::mutex g_ballisticMtx; // Dedicated lock so 1ms ballistic playback never contends with aim/trigger tick
std::unique_ptr<control::RecoveredAimController> g_controller;
runtime::ballistics::LibraryPlayback g_ballisticPlayback;
std::shared_ptr<const Config> g_ballisticSettings;
std::shared_ptr<const Config> g_appliedConfigSnapshot;
int g_appliedConfigHotkey = -1;
bool g_appliedConfigScope = false;
bool g_appliedConfigSecondary = false;
bool g_appliedConfigUnlockY = false;

// Called with g_mtx held. Compiling a profile builds several vectors, and
// setConfig copies them into the controller, so do it only when inputs change.
void configureController(const std::shared_ptr<const Config>& snapshot,
                         int hotkeyIndex, bool scopeActive, bool secondaryActive,
                         bool unlockYActive)
{
    if (!g_controller)
    {
        g_controller = std::make_unique<control::RecoveredAimController>();
        g_appliedConfigSnapshot.reset();
    }
    if (g_appliedConfigSnapshot == snapshot
        && g_appliedConfigHotkey == hotkeyIndex
        && g_appliedConfigScope == scopeActive
        && g_appliedConfigSecondary == secondaryActive
        && g_appliedConfigUnlockY == unlockYActive)
        return;

    const Config& cfg = *snapshot;
    const HotkeyProfile& hk = cfg.hotkeys[static_cast<size_t>(hotkeyIndex)];
    if (g_appliedConfigHotkey != hotkeyIndex || g_appliedConfigScope != scopeActive ||
        g_appliedConfigSecondary != secondaryActive)
        g_controller->resetCompensation();
    auto pid = pidForProfile(hk, scopeActive, secondaryActive);
    pid.maskX = hk.unlock_x;
    pid.maskY = unlockYActive;
    if (g_appliedConfigUnlockY != unlockYActive)
        g_controller->resetPidAxes(false, true);
    auto controllerConfig = toControllerConfig(flattenProfile(
        hk, cfg.detection_resolution, cfg.class_filters, cfg));
    controllerConfig.yWeakeningEnabled=hk.y_weakening_enabled;
    controllerConfig.yWeakeningReturnStrength=hk.y_weakening_return_strength;
    controllerConfig.yWeakeningTopPercent=hk.y_weakening_top_percent;
    controllerConfig.yWeakeningBottomPercent=hk.y_weakening_bottom_percent;
    controllerConfig.targetSwitchDelayMs=hk.target_switch_delay_ms;
    controllerConfig.world = runtime::worldSettingsFor(cfg);
    controllerConfig.worldBank = scopeActive ? 2 : secondaryActive ? 1 : 0;
    controllerConfig.world.distanceAimEnabled &= hk.world_distance_aim_allowed[controllerConfig.worldBank];
    controllerConfig.worldContext = runtime::worldContextKey(cfg);
    if (cfg.head_body_fusion_enabled && hk.head_body_fusion_enabled) {
        controllerConfig.headClassId = cfg.head_body_head_class_id;
        controllerConfig.bodyClassId = cfg.head_body_body_class_id;
    }
    g_controller->setConfig(controllerConfig, pid);
    g_appliedConfigSnapshot = snapshot;
    g_appliedConfigHotkey = hotkeyIndex;
    g_appliedConfigScope = scopeActive;
    g_appliedConfigSecondary = secondaryActive;
    g_appliedConfigUnlockY = unlockYActive;
}

std::shared_ptr<MouseThread> g_mouse;
std::mutex g_mouse_mtx;
bool g_mouseSecondaryEnabled=false;

std::shared_ptr<MouseThread> ensureMouse()
{
    std::lock_guard<std::mutex> lk(g_mouse_mtx);
    const auto snap = runtime_config::read();
    const bool secEnabled = snap && snap->secondary_box.enabled;
    if (g_mouse && g_mouseSecondaryEnabled != secEnabled) g_mouse.reset();
    if (g_mouse)
        return g_mouse;

    MouseRuntimeParams params;
    params.detection_resolution = snap ? snap->detection_resolution : 320;
    MakcuConnection* makcu = nullptr;
    MakcuNewConnection* makcuNew = nullptr;
    MakcuNewConnection* makcuNewKbd = nullptr;
    KmboxNetConnection* kmboxNet = nullptr;
    std::shared_ptr<mouse_driver::IDriver> dhzbox;
    std::shared_ptr<mouse_driver::IDriver> ferrumDriverLocal;
    std::shared_ptr<mouse_driver::IDriver> catDriverLocal;
    std::shared_ptr<mouse_driver::CpboxDriver> cpboxDriverLocal;
    std::shared_ptr<mouse_driver::IDriver> pnaDriverLocal;
    std::shared_ptr<mouse_driver::IDriver> oliverBoxLocal;
    std::shared_ptr<mouse_driver::IDriver> windowsDriverLocal;
    /* ★ JANUS：全局是 shared_ptr<JanusDriver>（比 IDriver 更具体），
     *   这里按其它后端的统一形态取成 IDriver。漏掉这一个 =
     *   JANUS 方式下 ensureMouse() 直接返回 nullptr，
     *   表现为"设备连上了、界面显示已连接，但瞄准完全没反应"。 */
    std::shared_ptr<mouse_driver::IDriver> janusDriverLocal,secondaryLocal;
    {
        std::lock_guard<std::mutex> lkDev(inputDeviceMutex);
        secondaryLocal=secondaryInputDriver;
        makcu = makcuSerial;
        makcuNew = makcuNewSerial;
        makcuNewKbd = makcuNewSerialKbd;
        kmboxNet = kmboxNetSerial;
        dhzbox = dhzboxDriver;
        ferrumDriverLocal = ferrumDriver;
        catDriverLocal = catDriver;
        cpboxDriverLocal = cpboxDriver;
        pnaDriverLocal = pnaDriver;
        if (oliverBoxDriver && oliverBoxDriver->isOpen()) oliverBoxLocal = oliverBoxDriver;
        windowsDriverLocal = windowsDriver;
        janusDriverLocal = std::static_pointer_cast<mouse_driver::IDriver>(janusDriver);
    }
    if (!makcu && !makcuNew && !kmboxNet && !dhzbox && !ferrumDriverLocal &&
        !catDriverLocal && !cpboxDriverLocal && !pnaDriverLocal && !windowsDriverLocal &&
        !janusDriverLocal && !oliverBoxLocal)
        return nullptr;

    std::shared_ptr<mouse_driver::IDriver> primary=oliverBoxLocal?oliverBoxLocal:windowsDriverLocal?windowsDriverLocal:cpboxDriverLocal?cpboxDriverLocal:
        dhzbox?dhzbox:catDriverLocal?catDriverLocal:ferrumDriverLocal?ferrumDriverLocal:pnaDriverLocal?pnaDriverLocal:janusDriverLocal;
    if (secEnabled) {
        if(!primary && makcu)primary=std::make_shared<mouse_driver::WrappedHybridDriver>(makcu,makcuNewKbd);
        if(!primary && makcuNew)primary=std::make_shared<mouse_driver::WrappedMakcuNewDriver>(makcuNew,makcuNewKbd);
        if(!primary && kmboxNet)primary=std::make_shared<mouse_driver::WrappedKmboxNetDriver>(kmboxNet);
        primary=std::make_shared<mouse_driver::RoleDriver>(primary,secondaryLocal);
    }
    g_mouseSecondaryEnabled = secEnabled;
    g_mouse = std::make_shared<MouseThread>(params,makcu,makcuNew,kmboxNet,makcuNewKbd,primary);
    return g_mouse;
}
std::chrono::steady_clock::time_point g_last_tick{};
bool g_first_tick = true;
int64_t g_last_capture_ns = 0;
runtime::PidRuntimeState g_pidRuntime;
bool g_wasCalibrating = false;
uint64_t g_frame_index = 0;
int g_last_active_hotkey = -1;
int g_flash_target_id = -1;
int g_flash_hotkey = -1;
int g_flash_mode = -1;
// 本拍命中的爆闪规则类别（-1 = 用的全局兜底阈值）。
int g_flash_class = -1;
bool g_flash_above = false;
runtime::AutoFlashConfirmation g_flash_confirmation;
int64_t g_flash_last_fire_ms = 0;
double g_flash_threshold = -1.0;
std::string g_flash_key;

void resetAutoFlash() {
    if (g_flash_target_id >= 0 || g_flash_above)
        macros::cancelAutoFlash();
    g_flash_target_id = -1;
    g_flash_hotkey = -1;
    g_flash_mode = -1;
    g_flash_class = -1;
    g_flash_above = false;
    g_flash_confirmation.reset();
}
int64_t g_hotkey_activated_ms = 0;
std::atomic<int> g_target_aim_hotkey{-1};
std::atomic<int64_t> g_target_aim_updated_ms{0};
std::atomic<int> g_trigger_firing_hotkey{-1};
int g_aim_delay_target_id = -1;
int64_t g_aim_delay_started_ms = 0;
bool g_aim_delay_ready = false;
int g_aim_delay_setting_ms = 0;

boss::AmTriggerFsm         g_trigger;
boss::TriggerLeftOutput  g_leftOutput;
boss::TriggerPrearm      g_prearm;
boss::ScopeShotLatch     g_scopeLatch;
boss::TriggerFlashPostController g_flashPost;
int g_lastTriggerMode = 0;
int64_t g_flashLastFrameNs = 0;
int64_t g_flashRequireCaptureNs = 0;
boss::TriggerTargetSelector g_triggerTargetSelector;
boss::ScopeController    g_scope{true};
boss::AutoStopController g_autoStop;
boss::PostShotTargetGuard g_postShotTarget;
bool g_seamlessPrepared = false;
int g_switch31IntervalMs = 0;
int64_t g_nextTriggerCycleMs = 0;

// 上一拍是否在用【开镜档】—— 只为"切档时打一行日志", 不参与控制。
// ★ 必须在 reset() 里归位, 否则新会话的第一拍会漏打/误打那行。
bool g_scopeCtlLast = false;
bool g_secondaryCtlLast = false;
bool g_secondaryTriggerLast = false;

// 自动开镜【点按档(mode 1)】的粘性状态: 按过一次右键之后, 游戏就一直在镜内。
// 3-1 切枪会关镜并清除此状态；否则粘到热键松开为止。
//
// ★ 为什么不能直接用它自己的 engaged(): 那一拍的 in_zone 一假就翻回 false,
//   但游戏里镜头还开着 —— 参数会跟着命中区来回翻, 与实机状态对不上。
// ★ mode 2(长按)不用它: 那种档右键真的按着才算在镜内, engaged() 就是真值。
bool g_scopeTapped = false;

mouse_async::Switch31ShotGate g_pendingSwitch31;
mouse_async::Switch31CycleGate g_switch31Cycle;
bool g_warnedSwitch31Unavailable = false;
int64_t nowMs();

// 只在本次自动扳机真的按下并松开左键后启动切枪。键盘线程独立运行，
// 即使之后丢框或松开热键，已经开出的这一枪仍会完成 3 → 1 → 1 → 1。
void finishSwitch31Shot(const std::shared_ptr<MouseThread>& mouse)
{
    const int64_t releasedAt = nowMs();
    const int delayMs = g_pendingSwitch31.onRelease(releasedAt);
    if (delayMs < 0) return;
    // One accepted shot ends this entire cycle; the next one must re-arm.
    g_trigger.reset();
    g_prearm.reset();
    g_scopeLatch.reset();
    g_postShotTarget.reset();
    g_nextTriggerCycleMs = releasedAt + g_switch31IntervalMs;
    if (!mouse)
    {
        std::cerr << "[Switch31] could not start keyboard sequence." << std::endl;
        return;
    }
    // 切枪会关镜。清掉点按档的粘性状态，让持续按住热键时下一枪重新开镜。
    // 长按档在发送切枪键之前也必须松开右键。
    const auto scopeRelease = g_scope.forceRelease();
    if (scopeRelease.release_right) mouse->releaseRightButton();
    g_scopeTapped = false;
    if (mouse->requestWeaponSwitch31(delayMs))
        g_switch31Cycle.onSubmitted();
    else {
        g_scopeLatch.reset();
        std::cerr << "[Switch31] could not start keyboard sequence." << std::endl;
    }
}

// Normal 3-1 clicks last at least 20 ms. Confirmed target loss releases
// immediately while preserving the successful shot's one keyboard sequence.
constexpr int kSwitch31MinPressMs = 20;
// 「按住时长」填 0 时使用的最短点击：低于一帧的点击（120fps 检测 ≈ 8ms）
// 会被游戏漏掉，表现为“不开枪”。显式填写大于 0 的时长仍按原值执行。
constexpr int kDefaultClickPressMs = 20;

void completeShot(const std::shared_ptr<MouseThread>& mouse)
{
    macros::notifyTriggerState(false);
    AutoCapture::set_trigger_active(false);
    if (!mouse) {
        g_leftOutput.deferRelease();
        g_pendingSwitch31.cancel();
        g_seamlessPrepared = false;
        return;
    }
    if (g_leftOutput.release(*mouse)) {
        g_trigger.restartCooldown(nowMs());
        finishSwitch31Shot(mouse);
    }
    g_seamlessPrepared = false;
}

// Called with g_mtx held. Keep flash-return/spin history for its own handler.
void resetShotWorkflow(const std::shared_ptr<MouseThread>& mouse)
{
    g_trigger.reset();
    g_prearm.reset();
    g_scopeLatch.reset();
    const auto scope = g_scope.forceRelease();
    g_scopeTapped = false;
    g_postShotTarget.reset();
    g_seamlessPrepared = false;
    g_aim_delay_target_id = -1;
    g_aim_delay_started_ms = 0;
    g_aim_delay_ready = false;
    if (mouse) {
        mouse->clearQueuedMoves();
        if (scope.release_right) mouse->releaseRightButton();
        mouse->restoreSeamlessStop();
        if (g_autoStop.active()) {
            // Failed cleanup must remain eligible for timer retries. A stale
            // continuous/preparing flag cannot satisfy the next shot's stop.
            g_autoStop.markFired(nowMs(), 0);
            if (mouse->maskRealKeyboard(0)) g_autoStop.reset();
        }
        // Return other input before a zero-delay keyboard worker can start 31.
        completeShot(mouse);
    } else {
        g_pendingSwitch31.cancel();
        g_autoStop.reset();
    }
    if (g_controller) g_controller->reset();
    g_pidRuntime.path().reset();
}

// 热键松开 / 控制器关闭时把还按着的鼠标键放开。
//
// ★★ 这两种情况下 tick() 会在函数最前面直接 return —— g_trigger/g_scope 再
//   也没有机会跑到"离开命中区/换目标"那些分支去主动松手, 左键(自动扳机长按)
//   与右键(自动开镜长按档)会一直卡在按下状态, 直到下次热键触发时凑巧转回
//   松开分支, 或者整个检测会话停止(module reset() 才会调 forceRelease())。
// 点按档也释放尚未结束的右键短按，并清空本次开镜资格。
void releaseHeldButtons()
{
    g_trigger_firing_hotkey.store(-1, std::memory_order_release);
    macros::notifyTriggerState(false);
    AutoCapture::set_trigger_active(false);
    std::lock_guard<std::mutex> lk(g_mtx);
    const bool releaseLeft = g_trigger.reset();
    g_postShotTarget.reset();
    g_scopeTapped = false;
    g_seamlessPrepared = false;
    g_nextTriggerCycleMs = 0;
    g_prearm.reset();
    g_scopeLatch.reset();
    g_flashPost.reset();
    g_flashLastFrameNs = g_flashRequireCaptureNs = 0;
    const auto act = g_scope.forceRelease();
    if (auto mouse = ensureMouse())
    {
        mouse->clearQueuedMoves();
        if (act.release_right)
            mouse->releaseRightButton();
        if (releaseLeft || g_pendingSwitch31.armed)
            completeShot(mouse);
        mouse->restoreSeamlessStop();
        if (g_autoStop.active())
        {
            if (g_autoStop.preparing()) g_autoStop.markFired(nowMs(), 0);
            if (mouse->maskRealKeyboard(0)) g_autoStop.reset();
        }
    }
    else {
        if (releaseLeft) g_leftOutput.deferRelease();
        g_pendingSwitch31.cancel();
    }
}

void releaseTargetButtons(int scopeMode, const TriggerParams& trigger, bool allowGrace)
{
    std::lock_guard<std::mutex> lk(g_mtx);
    g_prearm.reset();
    g_scopeLatch.reset();
    const bool retain = allowGrace && trigger.trigger_enabled &&
        !trigger.trigger_weapon_switch31 && !g_pendingSwitch31.armed;
    boss::TargetLossRelease release;
    if (retain) {
        release = boss::releaseOnTargetLoss(g_trigger, g_scope, scopeMode,
            nowMs(), trigger.trigger_loss_delay_ms, false);
    } else {
        release.left = g_trigger.reset();
        release.right = g_scope.forceRelease().release_right;
    }
    if (auto mouse = ensureMouse())
    {
        if (release.right && !mouse->releaseRightButton())
            g_scope.retryTapRelease(nowMs());
        if (release.left)
            completeShot(mouse);
        if (!retain) {
            g_scopeTapped = false;
            g_postShotTarget.reset();
            g_seamlessPrepared = false;
            mouse->restoreSeamlessStop();
        }
        if (g_autoStop.active())
        {
            if (g_autoStop.preparing()) g_autoStop.markFired(nowMs(), 0);
            if (mouse->maskRealKeyboard(0)) g_autoStop.reset();
        }
    }
    else {
        if (release.left) g_leftOutput.deferRelease();
        g_pendingSwitch31.cancel();
    }
}

int64_t nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

}

namespace
{

// 说明: 原先这里有个 readPhysicalMoveKeys(), 用 GetAsyncKeyState 读玩家按住的
// W/A/S/D —— 那是"注入反向键刹车"方案才需要的输入(要判断该反哪个方向)。
// 现在急停改成"整段屏蔽真实键盘", 与按了哪个方向无关, 该函数已无调用者, 删除。

runtime::CrosshairFrameHold g_crosshairHold;
runtime::ClassCrosshairResolver g_classCrosshairHold;
runtime::CrosshairFrameHold::Source g_controlPivotSource = runtime::CrosshairFrameHold::Source::Center;
int g_controlPivotSourceCode = 0;
int g_controlPivotAgeFrames = 0;

control::Vec2 resolveCrosshair(const Config& cfg, const HotkeyProfile& hk, bool& fresh,
                              const runtime::FrameContext& frame,
                              const runtime::FrameCrosshair& pivot,
                              const std::vector<control::Candidate>& classCrosshairCandidates,
                              int activeIdx, int batchVersion)
{
    const auto size = runtime::detectionSize(cfg.detection_resolution,cfg.adaptive_inference_size);
    const double center = size.width*0.5, centerY = size.height*0.5;

    if (!hk.crosshair_detect_enabled && !hk.class_crosshair_enabled && !hk.laser_detect_enabled)
    {
        g_crosshairHold.reset();
        g_classCrosshairHold.reset();
        g_controlPivotSource = runtime::CrosshairFrameHold::Source::Center;
        g_controlPivotSourceCode = 0;
        g_controlPivotAgeFrames = 0;
        fresh = true;
        return control::Vec2{ center, centerY };
    }

    if (hk.class_crosshair_enabled)
    {
        g_crosshairHold.reset();
        const auto& crosshair = crosshairProfileFor(cfg, activeIdx);
        runtime::ClassCrosshairSettings settings;
        settings.classId = crosshair.crosshair_class_id;
        settings.offsetX = crosshair.crosshair_class_offset_x;
        settings.offsetY = crosshair.crosshair_class_offset_y;
        settings.minConfidence = crosshair.crosshair_class_min_conf;
        settings.fovWidth = crosshair.crosshair_class_fov_w;
        settings.fovHeight = crosshair.crosshair_class_fov_h;
        settings.maxDevXPercent = crosshair.crosshair_max_deviation_x_percent;
        settings.maxDevYPercent = crosshair.crosshair_max_deviation_y_percent;
        settings.colorEnhance = crosshair.crosshair_class_color_enhance;

        const auto resolved = g_classCrosshairHold.resolve(
            frame, classCrosshairCandidates, settings, cfg.confidence_threshold,
            pivot, activeIdx, cfg.detection_resolution, size.height, batchVersion,
            !crosshair.crosshair_force_new_result);
        if (!runtime::crosshairReplacementReady(nowMs(), g_hotkey_activated_ms,
                                                crosshair.crosshair_activation_delay_ms)) {
            g_controlPivotSource = runtime::CrosshairFrameHold::Source::Center;
            g_controlPivotSourceCode = 0;
            g_controlPivotAgeFrames = 0;
            fresh = true;
            return {center, centerY};
        }
        g_controlPivotSourceCode = static_cast<int>(resolved.source);
        g_controlPivotAgeFrames = g_classCrosshairHold.ageFrames();
        g_controlPivotSource = resolved.source == runtime::ClassCrosshairResolver::Source::Center
            ? runtime::CrosshairFrameHold::Source::Center
            : resolved.source == runtime::ClassCrosshairResolver::Source::PreviousFrame
                ? runtime::CrosshairFrameHold::Source::PreviousFrame
                : runtime::CrosshairFrameHold::Source::CurrentFrame;
        fresh = resolved.fresh;
        return {resolved.x, resolved.y};
    }

    if (hk.crosshair_detect_enabled)
    {
        g_classCrosshairHold.reset();
        const auto& crosshair=crosshairProfileFor(cfg,activeIdx);
        const auto resolved = g_crosshairHold.resolve(frame,pivot,activeIdx,
            cfg.detection_resolution,crosshair.crosshair_algorithm,batchVersion,
            size.height,!crosshair.crosshair_force_new_result);
        if (!runtime::crosshairReplacementReady(nowMs(),g_hotkey_activated_ms,
                                               crosshair.crosshair_activation_delay_ms)) {
            g_controlPivotSource = runtime::CrosshairFrameHold::Source::Center;
            g_controlPivotSourceCode = 0;
            g_controlPivotAgeFrames = 0;
            fresh = true;
            return {center,centerY};
        }
        g_controlPivotSource = resolved.source;
        g_controlPivotSourceCode = static_cast<int>(resolved.source);
        g_controlPivotAgeFrames = g_crosshairHold.ageFrames();
        // Preserve the observation's freshness: neither a held point nor
        // the center is a new same-frame color hit. The controller profile
        // separately allows those bounded fallbacks (requireFreshCrosshair=false).
        fresh = resolved.source == runtime::CrosshairFrameHold::Source::CurrentFrame;
        return {resolved.x,resolved.y};
    }
    g_crosshairHold.reset();
    g_classCrosshairHold.reset();
    g_controlPivotSource = runtime::CrosshairFrameHold::Source::Center;
    g_controlPivotSourceCode = 0;
    g_controlPivotAgeFrames = 0;
    // Laser retains its existing asynchronous freshness policy.
    const auto snap = crosshair_runtime::read();
    const auto now = std::chrono::steady_clock::now();
    const bool usable =
        snap.valid &&
        snap.ts.time_since_epoch().count() != 0 &&
        std::chrono::duration<double, std::milli>(now - snap.ts).count() <=
            static_cast<double>(crosshair_runtime::kFreshnessMs);

    if (usable)
    {
        fresh = true;
        return control::Vec2{ snap.x, snap.y };
    }

    fresh = false;
    return control::Vec2{ center, centerY };
}

}

namespace {
bool canLatchClicks(const TriggerParams& trigger)
{
    return trigger.trigger_enabled && trigger.trigger_click_until_release &&
        trigger.trigger_mode == 0 && !trigger.trigger_weapon_switch31 &&
        !g_trigger.holding();
}

struct TriggerExecution {
    bool attempted = false;
    bool sent = false;
    bool stopReady = false;
    int fireDuration = 0;
};

TriggerExecution advanceTrigger(const std::shared_ptr<MouseThread>& mouse, const Config& cfg, const TriggerParams& trigger,
                                const boss::AmTriggerFsm::Input& tin, bool switchPulse, bool shotZone,
                                int64_t captureNs, uint64_t sequence)
{
    const int64_t ms = tin.now_ms;
    const bool methodOk = cfg.input_method == "MAKCU" ||
                          cfg.input_method == "MAKCUNEW" ||
                          cfg.input_method == "KMBOXNET" ||
                          cfg.input_method == "FERRUM" ||
                          cfg.input_method == "PNA" ||
                          cfg.input_method == "DHZBOX_MINI" ||
                          cfg.input_method == "JANUS";
    const bool maskCapable = methodOk &&
        mouse->supports(mouse_driver::kCapKeyboardMask);
    const bool seamlessStopEnabled = trigger.trigger_auto_stop == 3 &&
        maskCapable && mouse->seamlessStopSupported();
    const bool timedStopEnabled = trigger.trigger_auto_stop == 1 && maskCapable;
    const bool continuousStopEnabled = trigger.trigger_auto_stop == 2 && maskCapable;
    const bool continuousWanted = continuousStopEnabled && trigger.trigger_enabled &&
        shotZone && !g_pendingSwitch31.armed;
    if (g_autoStop.continuous() && !continuousWanted &&
        mouse->maskRealKeyboard(0))
        g_autoStop.reset();
    if (continuousWanted)
    {
        if (g_autoStop.active() && !g_autoStop.continuous() &&
            mouse->maskRealKeyboard(0))
            g_autoStop.reset();
        if (mouse->keyboardMaskExpires() &&
            g_autoStop.continuousNeedsRefresh(ms) &&
            mouse->maskRealKeyboard(0))
            g_autoStop.reset();
        if (!g_autoStop.active() && mouse->maskRealKeyboard(2000))
            g_autoStop.markContinuous(ms);
    }
    const int stopBeforeMs = timedStopEnabled
        ? std::clamp(trigger.trigger_stop_before_ms, 0, 1000) : 0;
    const int stopAfterMs = timedStopEnabled
        ? std::clamp(trigger.trigger_stop_after_ms, 0, 1000) : 0;

    const int requestedDuration = switchPulse
        ? std::max(trigger.trigger_fire_duration, kSwitch31MinPressMs)
        : trigger.trigger_fire_duration;
    const int fireDuration = requestedDuration > 0 ? requestedDuration : kDefaultClickPressMs;
    const int cooldownMs = trigger.trigger_fire_interval;
    const int cooldownJitter = trigger.trigger_interval_jitter_ms;
    const int burstGap = !switchPulse && trigger.trigger_click_gap_ms >= 0
        ? trigger.trigger_click_gap_ms : -1;
    const int burstGapJitter = !switchPulse && trigger.trigger_click_gap_jitter_ms >= 0
        ? trigger.trigger_click_gap_jitter_ms : 0;

    boss::AmTriggerFsm::Action tAct;
    if (trigger.trigger_enabled)
    {
        runtime::timing::Scope triggerTime(runtime::timing::Step::Trigger, captureNs, sequence);
        tAct = g_trigger.tick(tin, g_trigger.holding(),
            trigger.trigger_fire_delay, fireDuration,
            cooldownMs,
            trigger.trigger_switch_cooldown_ms,
            trigger.trigger_delay_jitter_ms,
            switchPulse ? 0 : trigger.trigger_duration_jitter_ms,
            cooldownJitter, stopBeforeMs,
            0, trigger.trigger_reaction_delay_ms,
            burstGap, burstGapJitter);
    }
    else if (g_trigger.reset())
        completeShot(mouse);

    if ((!timedStopEnabled || !trigger.trigger_enabled ||
         g_trigger.phase() != boss::TriggerPhase::Delay) &&
        !tAct.fired &&
        g_autoStop.preparing())
    {
        g_autoStop.markFired(ms, 0);
        if (mouse->maskRealKeyboard(0)) g_autoStop.reset();
    }

    if (tAct.prepare_fire && timedStopEnabled)
    {
        // Firmware does not extend an active mask window. Replace it
        // if a new shot begins during the previous post-shot window.
        if (g_autoStop.active() && mouse->maskRealKeyboard(0))
            g_autoStop.reset();
        if (!g_autoStop.active() && mouse->maskRealKeyboard(2000))
            g_autoStop.markPrepared();
    }
    if (tAct.fired && timedStopEnabled && stopBeforeMs == 0)
    {
        if (!g_autoStop.preparing())
        {
            if (g_autoStop.active() && mouse->maskRealKeyboard(0))
                g_autoStop.reset();
            if (!g_autoStop.active() && mouse->maskRealKeyboard(2000))
                g_autoStop.markPrepared();
        }
    }

    if (tAct.fired && seamlessStopEnabled && !g_seamlessPrepared)
        g_seamlessPrepared = mouse->startSeamlessStop(trigger.trigger_stop_restore_ms);
    if (tAct.release_left)
        completeShot(mouse);
    const bool stopReady = (!timedStopEnabled || g_autoStop.preparing()) &&
                           (!continuousStopEnabled || g_autoStop.continuous()) &&
                           (!seamlessStopEnabled || g_seamlessPrepared);
    const bool sentShot = tAct.press_left && stopReady &&
                          !mouse->weaponSwitch31Busy() &&
                          !g_leftOutput.pending() &&
                          g_leftOutput.press(*mouse);
    if (tAct.press_left && !sentShot)
    {
        // 状态机提出开枪请求不等于驱动已经发出左键。失败时撤销
        // 本次射击准备，不能留下急停，也不能把它算成切枪资格。
        g_trigger.rejectPress(nowMs());
        if (g_leftOutput.pending() && g_leftOutput.retry(*mouse))
            g_trigger.restartCooldown(nowMs());
        g_seamlessPrepared = false;
        mouse->restoreSeamlessStop();
        if (g_autoStop.preparing() && mouse->maskRealKeyboard(0))
            g_autoStop.reset();
    }
    if (sentShot) g_trigger.confirmPress(nowMs());
    if (sentShot && timedStopEnabled && g_autoStop.preparing())
        g_autoStop.markFired(nowMs(), stopAfterMs);
    if (sentShot && g_autoStop.shouldCancel(nowMs()) &&
        mouse->maskRealKeyboard(0))
        g_autoStop.reset();
    return {tAct.press_left, sentShot, stopReady, fireDuration};
}

void notifyShot(int classId)
{
    macros::notifyTriggerState(true);
    AutoCapture::set_trigger_active(true, classId);
}

}

void serviceBallisticOutput()
{
    std::lock_guard outputLock(macros::outputMutex());
    const auto cfg = runtime_config::read();
    std::shared_ptr<MouseThread> mouse;
    int deltaX = 0, deltaY = 0;
    {
        std::lock_guard lock(g_ballisticMtx);
        if (!cfg) {
            g_ballisticPlayback = {};
            g_ballisticSettings.reset();
            return;
        }
        if (g_ballisticSettings != cfg) {
            if (g_ballisticSettings)
                g_ballisticPlayback.updateConfiguration(*g_ballisticSettings, *cfg, bloody_library::find);
            g_ballisticSettings = cfg;
        }
        mouse = (cfg->recoil_global_enabled || cfg->recoil_link_enabled) &&
            !macros::ownsOutput() && !runtime::FfCalibrationSession::instance().active() &&
            !runtime::ballistics::g_suspendBallisticForLiveFit.load(std::memory_order_acquire)
            ? ensureMouse() : nullptr;
        const int activeIdx = runtime::g_active_hotkey_index.load();
        const bool triggerFiring = activeIdx >= 0 &&
            g_trigger_firing_hotkey.load(std::memory_order_acquire) == activeIdx;
        const bool aimTriggered = (activeIdx >= 0 && activeTargetHotkey() == activeIdx) || triggerFiring;
        const auto delta = g_ballisticPlayback.advance(*cfg, activeIdx, nowMs(), [triggerFiring](const auto& key) {
            if (triggerFiring && key == "LeftMouseButton") return true;
            return isAllKeysPressed({key});
        }, bloody_library::find, mouse && !mouse->weaponSwitch31Busy(), aimTriggered);
        deltaX = delta.x;
        deltaY = delta.y;
    }
    if (mouse && (deltaX || deltaY)) mouse->sendRawMove(deltaX, deltaY);
}

bool serviceTriggerOutput(bool allowLatchedRepeat)
{
    if (!license::ApplyRuntimeOutputGate(true)) return false;
    std::lock_guard<std::recursive_mutex> outputLock(macros::outputMutex());
    if (macros::ownsOutput()) return false;
    std::unique_lock<std::mutex> lock(g_mtx);
    const int64_t ms = nowMs();
    const auto snapshot = runtime_config::read();
    const int activeIdx = runtime::g_active_hotkey_index.load();
    const bool secondary = runtime::g_secondary_aim_hotkey_index.load() == activeIdx;
    const bool sameHotkey = snapshot && activeIdx >= 0 && activeIdx == g_last_active_hotkey &&
        activeIdx < static_cast<int>(snapshot->hotkeys.size()) && secondary == g_secondaryTriggerLast;
    const auto* hk = sameHotkey ? &snapshot->hotkeys[activeIdx] : nullptr;
    const TriggerParams trigger = !hk ? TriggerParams{} : secondary && hk->secondary_trigger_custom
        ? hk->secondary_trigger : triggerParamsOf(*hk);
    const int scopeMode = boss::scopeMode(trigger.trigger_auto_scope);
    const auto mode = trigger.trigger_weapon_switch31 ? boss::AmFireMode::SmartClick
        : boss::amFireMode(trigger.trigger_fire_mode, trigger.trigger_fire_duration);
    if ((g_trigger.started() || g_postShotTarget.active() || g_scope.engaged()) &&
        (!sameHotkey || !trigger.trigger_enabled || trigger.trigger_mode != g_lastTriggerMode ||
         mode != g_trigger.mode() || scopeMode != g_scope.mode() ||
         runtime::FfCalibrationSession::instance().active())) {
        lock.unlock();
        releaseHeldButtons();
        return true;
    }
    if (g_autoStop.shouldCancel(ms)) {
        auto mouse = ensureMouse();
        if (!mouse || mouse->maskRealKeyboard(0)) g_autoStop.reset();
    }
    if (g_scope.takeTapReleaseIfDue(ms)) {
        auto mouse = ensureMouse();
        if (!mouse || !mouse->releaseRightButton()) g_scope.retryTapRelease(ms);
    }
    const bool recoveringRelease = g_leftOutput.pending();
    if (recoveringRelease) {
        if (auto mouse = ensureMouse(); mouse && g_leftOutput.retry(*mouse)) {
            g_trigger.restartCooldown(nowMs());
            finishSwitch31Shot(mouse);
        }
    }
    if (g_trigger.releaseIfDue(ms)) {
        completeShot(ensureMouse());
    } else if (allowLatchedRepeat && !recoveringRelease && hk && canLatchClicks(trigger) &&
               g_trigger.acceptedClick()) {
        if (auto mouse = ensureMouse(); mouse && !mouse->weaponSwitch31Busy()) {
            const bool scopeAllowed = std::find(hk->keys.begin(), hk->keys.end(), "RightMouseButton") == hk->keys.end();
            const bool ready = g_scope.ready(scopeAllowed, scopeMode, 0, ms, trigger.trigger_scope_delay_ms);
            const auto shot = advanceTrigger(mouse, *snapshot, trigger, {true, ready, -1, ms}, false, true, 0, 0);
            if (shot.sent) notifyShot(g_postShotTarget.classId());
        }
    }
    g_trigger_firing_hotkey.store(
        (sameHotkey && trigger.trigger_enabled && g_trigger.pressed()) ? activeIdx : -1,
        std::memory_order_release);
    return recoveringRelease || g_leftOutput.pending();
}

bool tick(int* consumedVersion)
{
    if (!license::ApplyRuntimeOutputGate(false))
    {
        g_target_aim_hotkey = -1;
        return false;
    }
    std::lock_guard<std::recursive_mutex> outputLock(macros::outputMutex());
    auto& calibration = runtime::FfCalibrationSession::instance();
    if (macros::ownsOutput()) {
        runtime::clearWorldSelection();
        if (calibration.active()) calibration.fail("宏接管了输出，标定中止");
        g_target_aim_hotkey = -1; resetAutoFlash(); return false;
    }
    const bool reconcilingRelease = serviceTriggerOutput(false);
    if (g_wasCalibrating && !calibration.active()) {
        if (auto mouse = ensureMouse()) { mouse->clearQueuedMoves(); mouse->consumeMovementFeedback(); }
        std::lock_guard<std::mutex> lk(g_mtx);
        if (g_controller) g_controller->reset();
        g_pidRuntime.path().reset(); g_pidRuntime.resetFeedback(); g_first_tick = true; g_last_capture_ns = 0;
        g_wasCalibrating = false;
    }
    const auto snapshot = runtime_config::read();
    if (!snapshot)
    {
        if (calibration.active()) calibration.fail("运行配置不可用，标定中止");
        g_target_aim_hotkey = -1;
        resetAutoFlash();
        return false;
    }
    const Config& cfg = *snapshot;

    auto deactivateHotkey = [] {
        runtime::clearWorldSelection();
        g_crosshairHold.reset();
        g_classCrosshairHold.reset();
        g_controlPivotSource = runtime::CrosshairFrameHold::Source::Center;
        g_controlPivotSourceCode = 0;
        g_controlPivotAgeFrames = 0;
        g_target_aim_hotkey = -1;
        resetAutoFlash();
        g_aim_delay_target_id = -1;
        g_aim_delay_started_ms = 0;
        g_aim_delay_ready = false;
        g_aim_delay_setting_ms = 0;
        if (g_last_active_hotkey < 0)
            return;
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            if (g_controller) g_controller->reset();
            g_triggerTargetSelector.reset();
            g_pidRuntime.path().reset();
            g_first_tick = true;
            g_last_capture_ns = 0;
            g_pidRuntime.resetFeedback();
            g_last_active_hotkey = -1;
            g_hotkey_activated_ms = 0;
        }
        g_scopeTapped = false;
        g_secondaryTriggerLast = false;
        releaseHeldButtons();
    };

    const int activeIdx = runtime::g_active_hotkey_index.load();
    if (activeIdx < 0)
    {
        if (calibration.active()) calibration.released();
        deactivateHotkey();
        return false;
    }
    if (activeIdx >= static_cast<int>(cfg.hotkeys.size()))
    {
        if (calibration.active()) calibration.fail("所选热键已不存在，标定中止");
        deactivateHotkey();
        return false;
    }
    const HotkeyProfile& hk = cfg.hotkeys[static_cast<size_t>(activeIdx)];

    const bool secondarySelected = runtime::g_secondary_aim_hotkey_index.load() == activeIdx;
    const TriggerParams primaryTrigger = triggerParamsOf(hk);
    const TriggerParams& trigger = secondarySelected && hk.secondary_trigger_custom
        ? hk.secondary_trigger : primaryTrigger;
    if (!hk.ctl_enabled && !trigger.trigger_enabled)
    {
        if (calibration.active()) calibration.fail("所选热键已停用，标定中止");
        deactivateHotkey();
        return false;
    }
    if (secondarySelected != g_secondaryTriggerLast)
    {
        releaseHeldButtons();
        g_scopeTapped = false;
        g_secondaryTriggerLast = secondarySelected;
    }
    const int triggerMode = trigger.trigger_enabled ? std::clamp(trigger.trigger_mode, 0, 2) : 0;
    if (triggerMode != g_lastTriggerMode)
    {
        releaseHeldButtons();
        if (auto mouse = ensureMouse()) mouse->consumeMovementFeedback();
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            g_pidRuntime.resetFeedback();
        }
        g_lastTriggerMode = triggerMode;
        g_pidRuntime.path().reset();
    }

    if (activeIdx != g_last_active_hotkey)
    {
        if (auto mouse = ensureMouse()) mouse->resetWeaponSwitch31Failure();
        g_target_aim_hotkey = -1;
        resetAutoFlash();
        g_aim_delay_target_id = -1;
        g_aim_delay_started_ms = 0;
        g_aim_delay_ready = false;
        g_aim_delay_setting_ms = 0;
        const bool hadOldHotkey = g_last_active_hotkey >= 0;
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            if (g_controller) g_controller->reset();
            g_triggerTargetSelector.reset();
            g_pidRuntime.path().reset();
            g_first_tick = true;
            g_last_capture_ns = 0;
            g_pidRuntime.resetFeedback();
            g_last_active_hotkey = activeIdx;
            g_hotkey_activated_ms = nowMs();
        }
        if (hadOldHotkey)
        {
            g_scopeTapped = false;
            releaseHeldButtons();
        }
    }

    std::vector<control::Candidate> candidates;
    std::vector<control::Candidate> classCrosshairCandidates;
    std::vector<control::Candidate> triggerCaptureDetections;
    const auto& activeCrosshairCfg = crosshairProfileFor(cfg, activeIdx);
    const int excludeCrosshairClass = hk.class_crosshair_enabled ? activeCrosshairCfg.crosshair_class_id : -1;
    const bool captureOnTrigger = cfg.auto_capture_enabled && cfg.auto_capture_trigger_only;
    bool detectionFresh = false;
    bool detectionFrameFresh = false;
    int64_t captureNs = 0;
    int64_t publishNs = 0;
    int detectedVersion = 0;
    runtime::FrameContext detectedFrame;
    runtime::FrameCrosshair detectedCrosshair;
    {
        std::lock_guard<std::mutex> lk(detectionBuffer.mutex);
        if (consumedVersion) {
            if (*consumedVersion == detectionBuffer.version) return false;
            *consumedVersion = detectionBuffer.version;
        }
        detectedFrame = detectionBuffer.frame_context;
        detectedVersion = detectionBuffer.version;
        detectedCrosshair = detectionBuffer.frame_crosshair;
        captureNs = detectionBuffer.frame_context.captured_ns > 0
            ? detectionBuffer.frame_context.captured_ns : detectionBuffer.frame_stamp_ns;
        publishNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
            detectionBuffer.stamp.time_since_epoch()).count();
        const size_t n = detectionBuffer.boxes.size();
        const auto size = runtime::detectionSize(cfg.detection_resolution,cfg.adaptive_inference_size);
        detectionFrameFresh = !detectionBuffer.staleLocked()
            && detectedFrame.width == size.width && detectedFrame.height == size.height;
        candidates.reserve(n);
        for (size_t i = 0; i < n; ++i)
        {
            const bool hasPrecise =
                (i < detectionBuffer.precise_boxes.size() &&
                 detectionBuffer.precise_boxes[i].width > 0.0f &&
                 detectionBuffer.precise_boxes[i].height > 0.0f);
            const cv::Rect& r = detectionBuffer.boxes[i];
            cv::Rect2f pr = hasPrecise ? detectionBuffer.precise_boxes[i]
                                       : cv::Rect2f(static_cast<float>(r.x),
                                                    static_cast<float>(r.y),
                                                    static_cast<float>(r.width),
                                                    static_cast<float>(r.height));
            control::Candidate c;
            c.box = control::Box{ static_cast<double>(pr.x), static_cast<double>(pr.y),
                                  static_cast<double>(pr.width), static_cast<double>(pr.height) };
            c.classId = (i < detectionBuffer.classes.size()) ? detectionBuffer.classes[i] : -1;
            c.confidence = (i < detectionBuffer.confidences.size())
                ? static_cast<double>(detectionBuffer.confidences[i]) : 0.0;
            if (captureOnTrigger) {
                auto label = c;
                // Keep the detector's original label geometry, before aim fusion/filtering.
                label.box = {double(r.x), double(r.y), double(r.width), double(r.height)};
                triggerCaptureDetections.push_back(label);
            }
            if (excludeCrosshairClass >= 0 && c.classId == excludeCrosshairClass) {
                classCrosshairCandidates.push_back(c);
                continue;
            }
            if (c.confidence <= cfg.confidence_threshold) continue;
            candidates.push_back(c);
        }
        detectionFresh = !candidates.empty() && detectionFrameFresh;
    }
    runtime::kx::ControlScope diagnostic(captureNs,detectedFrame.sequence);
    diagnostic.row.hotkey=activeIdx;diagnostic.row.candidates=int(candidates.size());
    diagnostic.row.fresh=detectionFrameFresh;
    // Trigger class selection uses the raw detections. Head/body fusion may
    // intentionally remove a head box from the aim path, but the trigger's
    // independently configured head class must remain available.
    std::vector<control::Candidate> triggerCandidates;
    triggerCandidates = candidates;
    const bool autoFlashEnabled = cfg.auto_flash_enabled && hk.auto_flash_enabled;
    const auto autoFlashCandidates = autoFlashEnabled ? candidates : std::vector<control::Candidate>{};
    if (cfg.head_body_fusion_enabled && hk.head_body_fusion_enabled) {
        control::fuseHeadBody(candidates, cfg.head_body_head_class_id,
                              cfg.head_body_body_class_id);
        if(cfg.world.enabled){const auto worldSettings=runtime::worldSettingsFor(cfg);
            control::fuseHeadBody(candidates,worldSettings.trainingHeadClass,worldSettings.trainingBodyClass);
            control::fuseHeadBody(candidates,worldSettings.combatHeadClass,worldSettings.combatBodyClass);
        }
    }
    bool crossFresh = false;
    const control::Vec2 cross = resolveCrosshair(cfg, hk, crossFresh,
                                               detectedFrame, detectedCrosshair,
                                               classCrosshairCandidates, activeIdx, detectedVersion);
    diagnostic.row.crossFresh=crossFresh;
    if (calibration.active()) {
        auto mouse = ensureMouse();
        if (!mouse || !mouse->supports(mouse_driver::kCapMove) || mouse->weaponSwitch31Busy()) {
            calibration.fail("没有可用的鼠标位移设备，或设备正在切枪");
            return false;
        }
        if (calibration.needsStart()) {
            mouse->clearQueuedMoves(); mouse->consumeMovementFeedback();
            releaseHeldButtons(); resetAutoFlash();
            std::lock_guard<std::mutex> lk(g_mtx);
            if (g_controller) g_controller->reset();
            g_trigger.reset(); g_scope.forceRelease(); g_pidRuntime.path().reset(); g_pidRuntime.resetFeedback();
            g_first_tick = true; g_last_capture_ns = 0;
        }
        g_wasCalibrating = true; g_target_aim_hotkey = -1;
        std::vector<control::Candidate> selected;
        if (detectionFrameFresh) for (const auto& c : candidates) {
            const bool allowed = hk.aim_classes.empty() || std::any_of(hk.aim_classes.begin(), hk.aim_classes.end(),
                [&](const HotkeyAimClass& a) { return a.class_id == c.classId && c.confidence >= a.min_conf; });
            const auto center = c.box.center();
            if (allowed && std::abs(center.x-cross.x) <= hk.fovX*0.5 &&
                           std::abs(center.y-cross.y) <= hk.fovY*0.5) selected.push_back(c);
        }
        const auto feedback = mouse->consumeMovementFeedback();
        std::vector<control::FfCalibrationMove> moves;
        for (const auto& e : feedback.events) moves.push_back({e.timestamp_us, {e.dx, e.dy}});
        const auto move = calibration.update(activeIdx, runtime::ffCalibrationNowUs(), captureNs/1000,
                                              selected, moves, feedback.failed);
        const bool sent = calibration.dispatch(move, [&](control::Counts counts) {
            mouse->sendRawMove(counts.x, counts.y, captureNs);
        });
        if (!calibration.active()) mouse->clearQueuedMoves();
        return sent;
    }
    const bool flashTurning = triggerMode == 2 &&
        g_flashPost.phase() == boss::TriggerFlashPostController::Phase::Turn;
    if (flashTurning) {
        // A fast camera turn yields motion-blurred, outdated boxes. Reacquire
        // only after the turn has finished and a post-move frame arrives.
        candidates.clear();
        triggerCandidates.clear();
        detectionFresh = false;
    }
    const std::vector<control::Candidate> flashCandidates = triggerMode == 0
        ? std::vector<control::Candidate>{}
        : (hk.trigger_classes.empty() ? candidates : triggerCandidates);

    // ── 自动开镜是否生效 ──────────────────────────────────────────────────
    //
    // 自动开镜(自动扳机按住的右键)生效 + 热键仍被按住 ⇒ 控制器改用【开镜档】
    // 那一整组参数, 而不是热键自己的默认档。
    //
    // ★ "算不算在镜内"按开镜方式分两种, 与实机镜头状态对齐:
    //   · mode 1 点按: 按过一次右键后保持镜内，切枪或松热键时清掉状态;
    //   · mode 2 长按:          右键真的按着才算 ⇒ 用开镜控制器自己的 engaged。
    //   mode 0(关闭) 两边都为假, 永远不切档。
    //
    // ★ 为什么读的是【上一拍】的状态: 开镜判定要用本拍的目标框(命中区),
    //   而目标框是控制器算完才有的 —— 本拍必然读不到本拍的判定。慢一拍 ≈ 几
    //   毫秒, 对"镜内换一套增益"没有影响; 也不去改动扳机/开镜的既有相位。
    const int scopeMode = boss::scopeMode(trigger.trigger_auto_scope);
    if (scopeMode != 1)
        g_scopeTapped = false;   // 换档/关掉 ⇒ 点按档的粘性状态作废
    if(scopeMode==4){
        auto scopeRules=hk.trigger_classes;
        if(scopeRules.empty())for(const auto& c:triggerCandidates){
            if(!hk.aim_classes.empty()&&std::none_of(hk.aim_classes.begin(),hk.aim_classes.end(),[&](const auto& r){return r.class_id==c.classId;}))continue;
            if(std::none_of(scopeRules.begin(),scopeRules.end(),[&](const auto& r){return r.class_id==c.classId;}))scopeRules.push_back({c.classId,.5f,.5f,100,100});
        }
        boss::TriggerTargetSelector visibleSelector;
        const bool visible=visibleSelector.select(triggerCandidates,scopeRules,cross,hk.fovX,hk.fovY,
            cfg.confidence_threshold,detectionFresh&&!flashTurning).valid;
        const bool physicalRight=std::find(hk.keys.begin(),hk.keys.end(),"RightMouseButton")!=hk.keys.end();
        std::lock_guard<std::mutex> lock(g_mtx);
        const int previous=g_scope.mode();
        const auto action=g_scope.tick(visible,trigger.trigger_enabled&&!physicalRight,scopeMode,0,nowMs());
        if(auto earlyMouse=ensureMouse()){
            if(previous!=scopeMode&&g_trigger.reset())completeShot(earlyMouse);
            if(action.release_right)earlyMouse->releaseRightButton();
            if(action.press_right&&!earlyMouse->pressRightButton())g_scope.forceRelease();
        }else g_scope.forceRelease();
    }
    bool scopeEngaged = false;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        scopeEngaged = trigger.trigger_enabled &&
                       ((scopeMode == 1) ? g_scopeTapped : g_scope.engaged());
    }
    // 本拍是否真的在用【开镜档】那一组参数 (日志与预览都用它)。
    const bool scopeCtlActive = scopeEngaged && hk.scope_ctl_enabled != 0;
    const bool secondaryCtlActive = !scopeCtlActive && secondarySelected;
    // 只统计驱动报告成功的位移；路径整形、队列覆盖和发送失败都在此之后结算。
    MouseThread::MovementFeedback movementFeedback;
    if (auto mouse = ensureMouse())
        movementFeedback = mouse->consumeMovementFeedback();
    if (triggerMode != 0 && g_flashPost.shotTargetLocked()) {
        // Keep the ordinary aim and trigger selectors on the enemy already
        // being fired at. Another visible enemy must wait for return or for
        // the current direction's next acquisition window.
        const control::Counts latestMove{movementFeedback.dx, movementFeedback.dy};
        auto keepCurrentTarget = [&](std::vector<control::Candidate>& list) {
            size_t best = list.size();
            double bestDistance = std::numeric_limits<double>::infinity();
            for (size_t i = 0; i < list.size(); ++i) {
                const double distance = g_flashPost.shotTargetDistance(list[i], latestMove);
                if (distance < bestDistance) {
                    bestDistance = distance;
                    best = i;
                }
            }
            if (best == list.size()) list.clear();
            else list = {list[best]};
        };
        keepCurrentTarget(candidates);
        keepCurrentTarget(triggerCandidates);
        detectionFresh = detectionFrameFresh && !candidates.empty();
    }

    const auto now = std::chrono::steady_clock::now();
    const bool unlockYBeforeUpdate = hk.unlock_y &&
        (hk.unlock_y_delay_ms <= 0 ||
         (g_aim_delay_target_id >= 0 && g_aim_delay_started_ms > 0 &&
          nowMs() - g_aim_delay_started_ms >= std::clamp(hk.unlock_y_delay_ms, 0, 5000)));
    double dtSec = 0.0;
    double trackingDtSec = 0.0;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        if (g_first_tick)
        {
            g_last_tick = now;
            g_first_tick = false;
            configureController(snapshot, activeIdx, scopeCtlActive, secondaryCtlActive,
                                unlockYBeforeUpdate);
            g_controller->reset();
            g_target_aim_hotkey = -1;
            // Seed controller dt, but evaluate the trigger on this first
            // observation too. Trigger deadlines use the monotonic clock.
            dtSec = 1.0 / std::max(60, cfg.capture_fps);
        }
        else dtSec = std::chrono::duration<double>(now - g_last_tick).count();
        // Frozen second-port timing: E8/0x168 velocity follows capture-frame
        // timestamps, while the PID derivative/integral uses the control tick.
        trackingDtSec = dtSec;
        if (captureNs > 0) {
            if (g_last_capture_ns > 0 && captureNs > g_last_capture_ns) {
                const double frameDt = (captureNs - g_last_capture_ns) * 1e-9;
                if (dtIsUsable(frameDt)) trackingDtSec = frameDt;
            }
            if (captureNs > g_last_capture_ns) g_last_capture_ns = captureNs;
        }
    }
    if (!dtIsUsable(dtSec))
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        if (g_controller) g_controller->reset();
        g_last_capture_ns = 0;
        g_pidRuntime.resetFeedback();
        g_target_aim_hotkey = -1;
        if (g_autoStop.continuous())
            if (auto mouse = ensureMouse(); mouse && mouse->maskRealKeyboard(0))
                g_autoStop.reset();
        g_last_tick = now;
        if (!detectionFrameFresh || !std::isfinite(dtSec) || dtSec <= kMaxDtSec)
            return false;
        // Color work or a scheduler pause can leave every control interval
        // above the cutoff. Resume from this fresh batch with seeded PID/track
        // state, rather than rejecting every slow frame indefinitely.
        g_pidRuntime.path().reset();
        if (auto mouse = ensureMouse()) mouse->clearQueuedMoves();
        dtSec = 1.0 / std::max(60, cfg.capture_fps);
        trackingDtSec = dtSec;
    }
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        g_last_tick = now;
    }
    const int64_t aimNs = runtime::latency::markAimConsume(captureNs, publishNs);
    runtime::timing::Scope preparationTime(runtime::timing::Step::ControlPrepare,captureNs,detectedFrame.sequence);

    // Physical input is sampled outside g_mtx, matching the keyboard
    // listener's device-lock order. The trigger's accepted press is sampled
    // below under g_mtx alongside the controller state.
    const bool physicalWeakFire = hk.y_weakening_enabled &&
        isAnyKeyPressed({"LeftMouseButton", "GamepadRT"});
    runtime::optics::setAutomaticAds(scopeEngaged);
    const bool boundAds = cfg.optic_auto_enabled && cfg.optic_ads_key_enabled;
    const bool ordinaryAds = !boundAds && (scopeEngaged || isAnyKeyPressed({"RightMouseButton","GamepadLT"}));
    const bool predictionFire=isAnyKeyPressed({"LeftMouseButton","GamepadRT"});

    if (auto mouse = ensureMouse(); mouse && mouse->weaponSwitch31Busy())
    {
        // Lua 切枪期间暂停整条瞄准/扳机链。清掉 PID 与轨迹余量，避免切回 1 后
        // 把切枪期间积累的误差一下子发出去；时钟仍逐拍更新。
        std::lock_guard<std::mutex> lk(g_mtx);
        if (g_controller) g_controller->reset();
        g_target_aim_hotkey = -1;
        if (g_autoStop.continuous() && mouse->maskRealKeyboard(0))
            g_autoStop.reset();
        g_pidRuntime.path().reset();
        return false;
    }

    if (auto mouse = ensureMouse()) {
        std::lock_guard<std::mutex> lk(g_mtx);
        if (g_switch31Cycle.finishIfReady(mouse->weaponSwitch31Busy(),
                                        mouse->weaponSwitch31FinishedNs())) {
            resetShotWorkflow(mouse);
            g_triggerTargetSelector.reset();
            g_pidRuntime.resetFeedback();
            g_target_aim_hotkey = -1;
            if (mouse->weaponSwitch31Failed())
                std::cerr << "[Switch31] incomplete sequence; stopped without restarting at 3. "
                             "Check the keyboard device and reactivate the hotkey." << std::endl;
        }
        if (!trigger.trigger_weapon_switch31) mouse->resetWeaponSwitch31Failure();
        if (trigger.trigger_weapon_switch31 && mouse->weaponSwitch31Failed()) return false;
        if (!g_switch31Cycle.acceptsFrame(detectionFrameFresh,
                captureNs > 0 ? captureNs : publishNs)) return false;
    }

    {
        // 只在【切档那一刻】打一行, 不刷屏 —— 用户要能确认它真的切了。
        if (scopeCtlActive != g_scopeCtlLast || secondaryCtlActive != g_secondaryCtlLast)
        {
            std::lock_guard<std::mutex> lk(g_mtx);
            if (g_controller) g_controller->reset();
            g_pidRuntime.path().reset();
            g_scopeCtlLast = scopeCtlActive;
            g_secondaryCtlLast = secondaryCtlActive;
            std::cout << (scopeCtlActive ? "[Aim] 开镜独立参数"
                       : secondaryCtlActive ? "[Aim] 第二套瞄准参数"
                                            : "[Aim] 默认瞄准参数")
                      << std::endl;
        }
    }

    control::ControlOutput out;
    control::Vec2 observedSelfMotionPx{};
    boss::TriggerTarget triggerTarget;
    using TargetState = boss::PostShotTargetGuard::State;
    TargetState shotTargetState = TargetState::Inactive;
    const bool recordReplay = runtime::ReplayBuffer::instance().enabled();
    std::vector<control::Candidate> replayCandidates;
    bool triggerPressedNow = false;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        triggerPressedNow = trigger.trigger_enabled && g_trigger.pressed();
        if (flashTurning) {
            if (g_controller) g_controller->reset();
            g_triggerTargetSelector.reset();
        }
        configureController(snapshot, activeIdx, scopeCtlActive, secondaryCtlActive,
                            unlockYBeforeUpdate);
        if (g_pidRuntime.selectAlgorithm(g_controller->algorithm())) {
            // Cancel queued old-mode movement, but retain already successful
            // sends as input facts in the independent feedback windows.
            if (auto modeMouse = ensureMouse()) modeMouse->clearQueuedMoves();
            runtime::setWorldControlAlgorithm(g_controller->algorithm());
            g_last_capture_ns = 0;
            trackingDtSec = dtSec;
            g_target_aim_hotkey = -1;
        }

        control::ControlInput in;
        in.predictionAds = ordinaryAds;
        if (cfg.optic_auto_enabled && (boundAds || ordinaryAds)) {
            const auto optic = runtime::optics::snapshot();
            if (boundAds) in.predictionAds = optic.boundAdsActive;
            if (in.predictionAds) {
                in.predictionConfirmed = optic.selection.confirmed;
                in.predictionScopeIndex = optic.selection.scope;
            }
        }
        in.predictionFire = predictionFire || triggerPressedNow;
        in.macro=macros::readDirective();
        in.candidates = std::move(candidates);
        in.cross = cross;
        in.dtSec = dtSec;
        in.trackingDtSec = trackingDtSec;
        const int64_t frameUs = captureNs > 0 ? captureNs / 1000
            : std::chrono::duration_cast<std::chrono::microseconds>(
                now.time_since_epoch()).count();
        for (const auto& event : movementFeedback.events)
            g_pidRuntime.addMovement({event.dx, event.dy, event.timestamp_us, event.source});
        const auto feedbackPid=pidForProfile(hk,scopeCtlActive,secondaryCtlActive);
        in.motionEventSum = g_pidRuntime.feedback().sample(frameUs, true, feedbackPid.motionDelayMs);
        observedSelfMotionPx = {in.motionEventSum.x * feedbackPid.motionPixelsPerCountX,
                                in.motionEventSum.y * feedbackPid.motionPixelsPerCountY};
        in.pendingMotionPx = g_pidRuntime.feedback().pendingCorrection(frameUs,
            feedbackPid.motionDelayMs, feedbackPid.motionPixelsPerCountX,
            feedbackPid.motionPixelsPerCountY);
        in.observationTimeUs = frameUs;
        in.nowUs = std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count();
        in.captureSequence = detectedFrame.sequence;
        if(cfg.world.enabled){
            runtime::setWorldControlBank(scopeCtlActive?2:secondaryCtlActive?1:0);
            in.worldObservation=runtime::readWorldObservation(in.captureSequence,in.observationTimeUs);
        }
        if (cfg.world.enabled && cfg.world.mode == 1) in.depth = depth::latest();
        in.frameIndex = ++g_frame_index;
        // A valid empty result advances target-loss state too. Treating it as
        // stale left the old selection alive across an entire blank interval,
        // adding two confirmation results to the next target's first move.
        in.detectionFrameFresh = detectionFrameFresh && !flashTurning;
        in.detectionFresh = cfg.world.enabled ? detectionFrameFresh && !flashTurning : detectionFresh;
        in.crosshairFresh = crossFresh;
        in.autoFire = trigger.trigger_enabled;
        in.firing = physicalWeakFire || triggerPressedNow;
        in.curveActive=hasConfiguredCurve(hk);

        preparationTime.finish();
        runtime::timing::Scope controllerTime(runtime::timing::Step::Controller,captureNs,detectedFrame.sequence);
        out = g_controller->update(in);
        controllerTime.finish();
        diagnostic.row.timeNs=runtime::latency::nowNs();
        diagnostic.row.hasTarget=out.hasTarget;diagnostic.row.engaged=out.engaged;
        diagnostic.row.idle=int(out.idleReason);diagnostic.row.targetId=out.targetId;
        diagnostic.row.targetClass=out.targetClassId;diagnostic.row.lockState=int(out.lockState);
        diagnostic.row.dx=out.counts.x;diagnostic.row.dy=out.counts.y;
        diagnostic.row.gate="controller_completed";
        if (cfg.world.enabled) runtime::publishWorldDecision(out.world);
        const auto fireMode = trigger.trigger_weapon_switch31
            ? boss::AmFireMode::SmartClick
            : boss::amFireMode(trigger.trigger_fire_mode, trigger.trigger_fire_duration);
        if (fireMode != g_trigger.mode()) g_postShotTarget.reset();
        if (g_trigger.configure(fireMode, trigger.trigger_loss_delay_ms,
                                trigger.trigger_confirm_frames, trigger.trigger_burst_count))
            completeShot(ensureMouse());
        if (trigger.trigger_enabled) {
            // Confirm loss against the original shot before filtering for the
            // aim controller's new target. This never gates aim output.
            const int requiredMisses = fireMode == boss::AmFireMode::Continuous &&
                triggerMode == 0 ? 2 : 1;
            shotTargetState = g_postShotTarget.observe(triggerCandidates, detectionFrameFresh,
                captureNs > 0 ? captureNs : publishNs, trigger.trigger_loss_delay_ms,
                observedSelfMotionPx, cfg.confidence_threshold, true, requiredMisses);
        }
        const bool finishClick = triggerMode == 0 && !trigger.trigger_weapon_switch31 &&
            g_trigger.pressed() && g_trigger.acceptedClick();
        if ((shotTargetState == TargetState::Lost && !canLatchClicks(trigger) && !finishClick) ||
            !trigger.trigger_enabled) {
            if (!trigger.trigger_enabled ? g_trigger.reset() : g_trigger.endTarget(nowMs()))
                completeShot(ensureMouse());
            g_postShotTarget.reset();
            g_triggerTargetSelector.reset();
            g_prearm.reset();
            g_scopeLatch.reset();
        }
        if (cfg.world.enabled && hk.ctl_enabled) {
            // The trigger retains its own part/range rules, but follows the same entity.
            // During a loss grace period there is no new observed target to fire at.
            if (!out.hasTarget) triggerCandidates.clear();
            else std::erase_if(triggerCandidates, [&](const control::Candidate& c) {
                const int partEntity=control::worldEntityForPart(out.world,c.classId,c.box);
                if(partEntity>=0)return partEntity!=out.targetId;
                const auto center = c.box.center();
                int bestId = -1; double best = std::numeric_limits<double>::infinity();
                for (const auto& entity : out.world.targets) {
                    if (!entity.observed) continue;
                    const auto& b = entity.box;
                    const bool inside = center.x >= b.x-b.w*.15 && center.x <= b.x+b.w*1.15 &&
                        center.y >= b.y-b.h*.2 && center.y <= b.y+b.h*1.2;
                    const auto ec = b.center();
                    const bool contains = ec.x >= c.box.x && ec.x <= c.box.x+c.box.w &&
                        ec.y >= c.box.y && ec.y <= c.box.y+c.box.h;
                    if (!inside && !contains) continue;
                    const double cost = (center-ec).norm()/std::max(1.,b.diagonal());
                    if (cost < best) { best = cost; bestId = entity.id; }
                }
                return bestId != out.targetId;
            });
        }
        auto rules = hk.trigger_classes;
        if (rules.empty()) {
            for (const auto& candidate : triggerCandidates) {
                if (!hk.aim_classes.empty() && std::none_of(hk.aim_classes.begin(), hk.aim_classes.end(),
                    [&](const auto& rule) { return rule.class_id == candidate.classId; })) continue;
                if (std::any_of(rules.begin(), rules.end(), [&](const auto& rule) {
                    return rule.class_id == candidate.classId; })) continue;
                rules.push_back({candidate.classId, 0.5f, 0.5f,
                    trigger.trigger_y_percent, trigger.trigger_y_percent});
            }
        }
        const auto priorityMode =
            (!hk.trigger_classes.empty() && trigger.trigger_priority_mode == 1)
                ? boss::TriggerPriority::Strict
                : boss::TriggerPriority::HitFirst;
        triggerTarget = g_triggerTargetSelector.select(
            triggerCandidates, rules, cross, hk.fovX, hk.fovY,
            cfg.confidence_threshold, detectionFresh&&!(hk.ctl_enabled&&out.idleReason==control::ControlOutput::IdleReason::SwitchDelay),
            priorityMode,
            {hk.ctl_enabled&&out.hasTarget&&detectionFresh,cfg.world.enabled&&hk.ctl_enabled,
             out.targetClassId,out.observedTargetBox,out.predictionOffset},
            static_cast<double>(trigger.trigger_min_zone_px));
        if (cfg.world.enabled && hk.ctl_enabled && triggerTarget.valid)
            triggerTarget.trackId = out.targetId;
        if (recordReplay)
            replayCandidates = std::move(in.candidates);
    }

    // Delay the first acquisition in this hotkey activation only. Once ready,
    // brief missing boxes, class changes and short macro pauses cannot start a
    // new delay and turn continuous tracking into repeated bursts.
    bool waitingForAim = false;
    bool clearPendingMoves = false;
    if (!out.engaged || !out.hasTarget) {
        g_target_aim_hotkey = -1;
    } else {
        const int64_t ms = nowMs();
        const int delayMs = std::clamp(hk.aim_delay_ms, 0, 2000);
        if (g_aim_delay_started_ms == 0 || g_aim_delay_setting_ms != delayMs) {
            g_aim_delay_started_ms = ms;
            g_aim_delay_ready = false;
            g_aim_delay_setting_ms = delayMs;
            clearPendingMoves = delayMs > 0;
        }
        g_aim_delay_target_id = out.targetId;
        if (!g_aim_delay_ready && ms - g_aim_delay_started_ms < delayMs) {
            waitingForAim = true;
            out.counts = {};
            std::lock_guard<std::mutex> lk(g_mtx);
            g_controller->resetPidAxes(true, true);
            g_controller->resetCompensation();
        } else {
            g_aim_delay_ready = true;
            g_target_aim_updated_ms = ms;
            g_target_aim_hotkey = (hk.ctl_enabled || triggerPressedNow) ? activeIdx : -1;
        }
        if (waitingForAim) g_target_aim_hotkey = -1;
    }
    if (clearPendingMoves)
        if (auto mouse = ensureMouse()) mouse->clearQueuedMoves();

    // Inspect every eligible raw part before fusion/selection; class priority
    // chooses an aim point, never which part may satisfy automatic flash.
    std::map<int, runtime::AutoFlashRule> flashQualified;
    int flashWitnessClass = -1;
    double flashWitnessArea = 0.0, flashWitnessThreshold = 0.0, bestFlashRatio = -1.0;
    double flashWitnessDistance=-1;
    if (autoFlashEnabled && detectionFrameFresh && cfg.detection_resolution > 0) {
        const bool distanceMode = cfg.auto_flash_mode == 1;
        const auto& rules = distanceMode ? cfg.auto_flash_distance_rules : cfg.auto_flash_rules;
        const bool perClass = runtime::hasFlashClassRules(rules);
        const auto size=runtime::detectionSize(cfg.detection_resolution,cfg.adaptive_inference_size);
        const double frameArea = double(size.width) * size.height;
        const double rx = std::max(1.0, hk.fovX * 0.5), ry = std::max(1.0, hk.fovY * 0.5);
        for (const auto& c : autoFlashCandidates) {
            if (!(c.box.w > 0.0) || !(c.box.h > 0.0)) continue;
            const auto part = std::find_if(hk.aim_classes.begin(), hk.aim_classes.end(),
                [&](const auto& ac) { return ac.class_id == c.classId; });
            const auto* rule = runtime::pickAutoFlashRule(rules, c.classId);
            if (perClass && (!rule || rule->class_id != c.classId)) continue;
            if (part == hk.aim_classes.end() && (!rule || rule->class_id != c.classId)) continue;
            if (part != hk.aim_classes.end() && c.confidence < part->min_conf) continue;
            const double dx = std::max(0.0, std::abs(c.box.centerX() - cross.x) - c.box.w * 0.5);
            const double dy = std::max(0.0, std::abs(c.box.centerY() - cross.y) - c.box.h * 0.5);
            if (dx > rx || dy > ry) continue;
            const double threshold = distanceMode?runtime::clampFlashDistance(rule?rule->area_percent:cfg.auto_flash_distance_meters)
                :runtime::clampFlashAreaPercent(rule ? rule->area_percent : cfg.auto_flash_area_percent);
            const double area = 100.0 * c.box.area() / frameArea;
            double meters=-1;
            if(distanceMode&&cfg.world.enabled){
                const int entityId=control::worldEntityForPart(out.world,c.classId,c.box);
                for(const auto& t:out.world.targets)if(t.id==entityId&&t.observed&&t.lastSeenUs==captureNs/1000){
                    // A smoothed estimate must not keep a target inside the flash
                    // threshold after the current measurement has moved outside it.
                    meters=t.rawRangeMeters>0?std::max(t.rangeMeters,t.rawRangeMeters):t.rangeMeters;break;
                }
            }
            const bool known=!distanceMode||(std::isfinite(meters)&&meters>0);
            const bool satisfied=distanceMode?runtime::flashDistanceSatisfied(meters,threshold):area>=threshold;
            const double ratio=distanceMode?(known?threshold/meters:-1.):area/threshold;
            if (known && satisfied)
                flashQualified.try_emplace(c.classId, runtime::AutoFlashRule{
                    c.classId, threshold, rule ? rule->confirmation_ms : cfg.auto_flash_confirmation_ms});
            if (known&&ratio > bestFlashRatio) {
                bestFlashRatio = ratio;
                flashWitnessClass = c.classId; flashWitnessArea = area; flashWitnessThreshold = threshold;
                flashWitnessDistance=meters;
            }
        }
    }
    if (triggerMode != 0 || !autoFlashEnabled || cfg.auto_flash_key.empty() ||
        !out.engaged || !out.hasTarget || cfg.detection_resolution <= 0) {
        resetAutoFlash();
    } else {
        if (g_flash_hotkey != activeIdx || g_flash_key != cfg.auto_flash_key || g_flash_mode!=cfg.auto_flash_mode) {
            resetAutoFlash();
            g_flash_hotkey = activeIdx;
            g_flash_key = cfg.auto_flash_key;
            g_flash_mode=cfg.auto_flash_mode;
        }
        if (g_flash_target_id != out.targetId) g_flash_confirmation.reset();
        g_flash_target_id = out.targetId;
        g_flash_class = flashWitnessClass;
        g_flash_threshold = flashWitnessThreshold;
        if (detectionFrameFresh) {
            const auto ms = nowMs();
            const auto observedMs = (captureNs > 0 ? captureNs : publishNs) / 1000000;
            const bool confirmed = g_flash_confirmation.observe(flashQualified, observedMs);
            if ((flashQualified.empty() || confirmed) &&
                runtime::advanceAutoFlashLatch(confirmed, cfg.auto_flash_mode == 0 || flashWitnessClass >= 0,
                    ms, g_flash_last_fire_ms, g_flash_above, cfg.auto_flash_cooldown_ms)) {
                macros::requestAutoFlash(cfg.auto_flash_key, activeIdx);
            }
        }
    }

    const bool unlockYActive = hk.unlock_y && out.engaged && out.hasTarget &&
        (hk.unlock_y_delay_ms <= 0 ||
         nowMs() - g_aim_delay_started_ms >= std::clamp(hk.unlock_y_delay_ms, 0, 5000));

    if (recordReplay)
    {
        runtime::ReplayFrame frame;
        frame.ts = now;
        frame.resolution = cfg.detection_resolution;
        frame.height = runtime::detectionSize(cfg.detection_resolution,cfg.adaptive_inference_size).height;
        frame.cross_x = cross.x;
        frame.cross_y = cross.y;
        frame.fov_radius_x = out.fovRadii.x;
        frame.fov_radius_y = out.fovRadii.y;
        frame.mask_x = hk.mask_x;
        frame.unlock_x = hk.unlock_x;
        frame.mask_y = hk.mask_y;
        frame.unlock_y = unlockYActive;
        frame.pivot_x = out.controlAnchor.x;
        frame.pivot_y = out.controlAnchor.y;
        frame.base_anchor_x = out.anchor.x;
        frame.base_anchor_y = out.anchor.y;
        frame.follow_strength_x = out.followStrength.x;
        frame.follow_strength_y = out.followStrength.y;
        frame.follow_motion_x = out.followMotion.x;
        frame.follow_motion_y = out.followMotion.y;
        frame.follow_preset_x = out.followPreset.x;
        frame.follow_preset_y = out.followPreset.y;
        frame.follow_state_x = out.followStateX;
        frame.follow_state_y = out.followStateY;
        frame.scope_params = scopeCtlActive;
        frame.secondary_params = secondaryCtlActive;
        frame.error_x = out.hasTarget ? out.controlAnchor.x - cross.x : 0.0;
        frame.error_y = out.hasTarget ? out.controlAnchor.y - cross.y : 0.0;
        frame.derivative_raw_x = out.derivativeRaw.x;
        frame.derivative_raw_y = out.derivativeRaw.y;
        frame.requested_dx = out.counts.x;
        frame.requested_dy = out.counts.y;
        // The feedback belongs to successful device sends since the previous tick.
        frame.mouse_dx = movementFeedback.dx;
        frame.mouse_dy = movementFeedback.dy;
        frame.hotkey_active = true;
        frame.locked_track_id = out.hasTarget ? out.targetId : -1;
        frame.boxes.reserve(replayCandidates.size() + (out.hasTarget ? 1 : 0));
        frame.class_ids.reserve(frame.boxes.capacity());
        frame.track_ids.reserve(frame.boxes.capacity());
        if (out.hasTarget)
        {
            frame.boxes.emplace_back(static_cast<int>(std::lround(out.targetBox.x)),
                                     static_cast<int>(std::lround(out.targetBox.y)),
                                     static_cast<int>(std::lround(out.targetBox.w)),
                                     static_cast<int>(std::lround(out.targetBox.h)));
            frame.class_ids.push_back(out.targetClassId);
            frame.track_ids.push_back(out.targetId);
        }
        for (const auto& candidate : replayCandidates)
        {
            frame.boxes.emplace_back(static_cast<int>(std::lround(candidate.box.x)),
                                     static_cast<int>(std::lround(candidate.box.y)),
                                     static_cast<int>(std::lround(candidate.box.w)),
                                     static_cast<int>(std::lround(candidate.box.h)));
            frame.class_ids.push_back(candidate.classId);
            frame.track_ids.push_back(-1);
        }
        runtime::ReplayBuffer::instance().push(std::move(frame));
    }

    // 预览跟踪框、瞄点和未输出原因；叠加只读，不参与控制。
    runtime::AimOverlayState s;
    {
        s.deadzones=out.deadzones;
        s.valid           = out.hasTarget;
        s.engaged         = out.engaged;
        s.box             = cv::Rect(static_cast<int>(std::lround(out.targetBox.x)),
                                     static_cast<int>(std::lround(out.targetBox.y)),
                                     static_cast<int>(std::lround(out.targetBox.w)),
                                     static_cast<int>(std::lround(out.targetBox.h)));
        s.filtered_cx     = out.filteredCenter.x;
        s.filtered_cy     = out.filteredCenter.y;
        s.anchor_x        = out.controlAnchor.x;
        s.anchor_y        = out.controlAnchor.y;
        s.base_anchor_x   = out.anchor.x;
        s.base_anchor_y   = out.anchor.y;
        s.base_error_x    = out.error.x;
        s.base_error_y    = out.error.y;
        s.crosshair_source=g_controlPivotSourceCode;
        s.crosshair_age_frames=g_controlPivotAgeFrames;
        s.cross_x = cross.x;
        s.cross_y = cross.y;
        s.fov_radius_x = out.fovRadii.x;
        s.fov_radius_y = out.fovRadii.y;
        s.mask_x = hk.mask_x;
        s.unlock_x = hk.unlock_x;
        s.mask_y = hk.mask_y;
        s.unlock_y = unlockYActive;
        s.pid_algorithm=g_controller->algorithm();s.ballistic_flags=out.ballisticFlags;
        s.ballistic_prediction_ms=out.ballisticPredictionMs;
        s.ballistic_prediction_ms_y=out.ballisticPredictionMsY;
        s.lead_requested=out.leadRequested;s.lead_applied=out.leadApplied;s.lead_limit=out.leadLimit;
        s.ballistic_requested_y=out.ballisticRequestedY;s.ballistic_applied_y=out.ballisticAppliedY;s.ballistic_limit_y=out.ballisticLimitY;
        s.follow_strength_x = out.followStrength.x;
        s.follow_strength_y = out.followStrength.y;
        s.follow_motion_x = out.followMotion.x;
        s.follow_motion_y = out.followMotion.y;
        s.follow_preset_x = out.followPreset.x;
        s.follow_preset_y = out.followPreset.y;
        s.follow_state_x = out.followStateX;
        s.follow_state_y = out.followStateY;
        s.target_id       = out.targetId;
        s.target_class_id = out.targetClassId;
        s.flash_class_id = flashWitnessClass;
        s.flash_area_percent = flashWitnessArea;
        s.flash_threshold_percent = flashWitnessThreshold;
        s.flash_mode=cfg.auto_flash_mode;s.flash_distance_meters=flashWitnessDistance;s.flash_distance_limit=flashWitnessThreshold;
        s.verdict         = static_cast<int>(out.lockState);
        s.idle_reason     = static_cast<int>(out.idleReason);
        s.scope_params    = scopeCtlActive;
        s.secondary_params = secondaryCtlActive;
        s.trigger_valid = trigger.trigger_enabled && triggerTarget.valid;
        s.trigger_in_zone = s.trigger_valid && triggerTarget.contains(cross);
        s.trigger_reason = !trigger.trigger_enabled
            ? runtime::TriggerOverlayReason::Disabled
            : !triggerTarget.valid ? runtime::TriggerOverlayReason::NoTarget
            : !s.trigger_in_zone ? runtime::TriggerOverlayReason::OutsideZone
            : runtime::TriggerOverlayReason::Ready;
        s.trigger_class_id = triggerTarget.classId;
        s.trigger_point_x = triggerTarget.point.x;
        s.trigger_point_y = triggerTarget.point.y;
        s.trigger_half_width = triggerTarget.halfWidth;
        s.trigger_half_height = triggerTarget.halfHeight;
        s.control_dt_ms   = dtSec * 1000.0;
        s.capture_age_ms  = captureNs > 0 && aimNs >= captureNs
            ? static_cast<double>(aimNs - captureNs) * 1e-6 : -1.0;
        s.derivative_raw_x = out.derivativeRaw.x;
        s.derivative_raw_y = out.derivativeRaw.y;
        runtime::publishAimOverlay(s);
    }

    auto mouse = ensureMouse();

    if (triggerMode != 0)
    {
        boss::TriggerFlashPostController::Settings settings;
        settings.mode = triggerMode;
        settings.pixelsPerCount = trigger.trigger_snap_px_per_count;
        settings.maxCounts = 500;
        settings.returnCountsPerSecond = std::max(12000, trigger.trigger_return_counts_per_second);
        settings.returnYPercent = trigger.trigger_return_y_percent;
        settings.spinCountsPerTurn = trigger.trigger_spin_counts_per_turn;
        settings.turnStepDegrees = trigger.trigger_spin_step_degrees;
        settings.turnDurationMs = trigger.trigger_spin_step_ms;
        settings.turnHoldMs = trigger.trigger_spin_hold_ms;
        settings.disappearMs = trigger.trigger_flash_disappear_ms;
        g_flashPost.configure(settings);

        // Ordinary aiming can send moves more frequently than new captures.
        // Requiring every observation to postdate the latest aim move would
        // starve the trigger of fresh frames. The stepped turn waits for
        // a capture after its own movement. A turn ignores detections until it
        // has finished and a settled post-turn capture becomes available.
        const auto flashPhase = g_flashPost.phase();
        const bool postTurnCaptureRequired = flashPhase == boss::TriggerFlashPostController::Phase::Return ||
            flashPhase == boss::TriggerFlashPostController::Phase::ReturnSettle ||
            flashPhase == boss::TriggerFlashPostController::Phase::Turn ||
            flashPhase == boss::TriggerFlashPostController::Phase::Settle ||
            flashPhase == boss::TriggerFlashPostController::Phase::Stopped;
        if (postTurnCaptureRequired)
            for (const auto& event : movementFeedback.events)
                g_flashRequireCaptureNs = std::max(g_flashRequireCaptureNs,
                                                   event.timestamp_us * 1000 + 20000000);
        else g_flashRequireCaptureNs = 0;
        const int64_t observationNs = captureNs > 0 ? captureNs : publishNs;
        const bool newFrame = detectionFrameFresh && publishNs > g_flashLastFrameNs &&
            (!postTurnCaptureRequired || observationNs > g_flashRequireCaptureNs);
        if (newFrame) g_flashLastFrameNs = publishNs;
        boss::TriggerFlashPostController::Input flashInput;
        flashInput.fresh = newFrame;
        flashInput.selected = triggerTarget.valid;
        flashInput.selectedClassId = triggerTarget.classId;
        flashInput.selectedBox = triggerTarget.box;
        flashInput.candidates = flashCandidates;
        for (const auto& candidate : flashCandidates) {
            if (!candidate.box.valid()) continue;
            bool allowed = false;
            if (!hk.trigger_classes.empty()) {
                allowed = std::any_of(hk.trigger_classes.begin(), hk.trigger_classes.end(),
                    [&](const TriggerAimClass& rule) { return rule.class_id == candidate.classId; });
            } else {
                allowed = std::any_of(hk.aim_classes.begin(), hk.aim_classes.end(),
                    [&](const HotkeyAimClass& rule) { return rule.class_id == candidate.classId; });
            }
            if (!allowed) continue;
            const auto center = candidate.box.center();
            if (std::abs(center.x - cross.x) <= hk.fovX * 0.5 + candidate.box.w * 0.5 &&
                std::abs(center.y - cross.y) <= hk.fovY * 0.5 + candidate.box.h * 0.5) {
                flashInput.scanCandidateVisible = true;
                break;
            }
        }
        flashInput.confirmedMove = {movementFeedback.dx, movementFeedback.dy};
        flashInput.feedbackArrived = !movementFeedback.events.empty();
        flashInput.nowMs = nowMs();
        const auto flash = g_flashPost.tick(flashInput);
        if (flash.cancelPendingMove && mouse) mouse->clearQueuedMoves();
        if (flash.blockNormal)
        {
            g_target_aim_hotkey = -1;
            releaseTargetButtons(scopeMode, trigger, flash.targetMissing);
            s.trigger_reason = runtime::TriggerOverlayReason::Cooldown;
            runtime::publishAimOverlay(s);
            if (mouse && (flash.move.x || flash.move.y))
                mouse->sendRawMove(flash.move.x, flash.move.y, captureNs, aimNs);
            return flash.move.x != 0 || flash.move.y != 0;
        }
    }

    const bool aimReady = (hk.ctl_enabled || triggerPressedNow) && out.engaged && !waitingForAim;
    diagnostic.row.ready=aimReady;diagnostic.row.waiting=waitingForAim;
    diagnostic.row.gate=!(hk.ctl_enabled || triggerPressedNow)?"control_disabled":waitingForAim?"aim_delay":
        !out.engaged?"not_engaged":"ready";
    // MISS alone cannot explain a stopped mouse: report the actual control
    // gates and the resolved pivot, at most once per second while held.
    if (hk.crosshair_detect_enabled || hk.class_crosshair_enabled) {
        static std::chrono::steady_clock::time_point lastPivotDiagnostic{};
        if (now - lastPivotDiagnostic >= std::chrono::seconds(1)) {
            lastPivotDiagnostic = now;
            const auto observation = detectedCrosshair.forDetection(detectedFrame,
                activeIdx, cfg.detection_resolution,
                runtime::detectionSize(cfg.detection_resolution,cfg.adaptive_inference_size).height);
            const char* source = g_controlPivotSourceCode == 3 ? "class+color"
                : g_controlPivotSourceCode == 4 ? "color-assist"
                : g_controlPivotSourceCode == 1 ? (hk.class_crosshair_enabled ? "class" : "frame")
                : g_controlPivotSourceCode == 2 ? "hold" : "center";
            std::cout << "[AimPivot] color=" << (observation ? "HIT" : "MISS")
                << " pivot=" << source << "(" << cross.x << "," << cross.y << ")"
                << " fresh=" << crossFresh << " detection=" << detectionFresh
                << " target=" << out.targetId << " idle=" << static_cast<int>(out.idleReason)
                << " enabled=" << hk.ctl_enabled << " delay=" << waitingForAim
                << " ready=" << aimReady << " counts=" << out.counts.x << "," << out.counts.y
                << " hardHold=" << out.deadzoneHoldX << "," << out.deadzoneHoldY
                << " unlock=" << hk.unlock_x << "," << unlockYActive
                << " driver=" << (mouse != nullptr) << " dtMs=" << dtSec * 1000.0
                << std::endl;
        }
    }
    int move_x = aimReady ? out.counts.x : 0;
    int move_y = aimReady ? out.counts.y : 0;
    const bool pathEnabled = hasConfiguredCurve(hk);
    // A curve can need the other axis even when the straight-line error on it
    // is inside the percent zone. Explicit user axis locks always take priority.
    const bool holdMoveX = hk.unlock_x || (!pathEnabled && out.deadzoneHoldX);
    const bool holdMoveY = unlockYActive || (!pathEnabled && out.deadzoneHoldY);
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        if (g_pidRuntime.pathMaskX() != holdMoveX || g_pidRuntime.pathMaskY() != holdMoveY) {
            g_pidRuntime.path().reset();
            if (mouse) mouse->clearQueuedMoves();
        }
        g_pidRuntime.pathMaskX() = holdMoveX;
        g_pidRuntime.pathMaskY() = holdMoveY;
        if (g_pidRuntime.pathEnabled() != pathEnabled) {
            g_pidRuntime.path().reset();
            if (mouse) mouse->clearQueuedMoves();
        }
        g_pidRuntime.pathEnabled() = pathEnabled;
        auto pathParams = pathParamsFrom(hk);
        const auto pathPid = pidForProfile(hk, scopeCtlActive, secondaryCtlActive);
        pathParams.pixels_per_count_x = pathPid.motionPixelsPerCountX;
        pathParams.pixels_per_count_y = pathPid.motionPixelsPerCountY;
        g_pidRuntime.path().configure(pathParams);
        if (aimReady && pathEnabled)
        {
            runtime::timing::Scope pathTime(runtime::timing::Step::Path,captureNs,detectedFrame.sequence);
            const auto shaped = g_pidRuntime.path().step(
                  holdMoveX ? cross.x : out.controlAnchor.x,
                  holdMoveY ? cross.y : out.controlAnchor.y,
                  cross.x,             cross.y,
                  dtSec,
                  out.targetId,
                  static_cast<double>(out.counts.x),
                  static_cast<double>(out.counts.y));
            move_x = static_cast<int>(std::lround(shaped.move_x));
            move_y = static_cast<int>(std::lround(shaped.move_y));
        }
    }
    // Path noise/curves must not reintroduce movement on a disabled axis.
    if (holdMoveX) move_x = 0;
    if (holdMoveY) move_y = 0;
    diagnostic.row.dx=move_x;diagnostic.row.dy=move_y;
    if(aimReady&&!move_x&&!move_y)diagnostic.row.gate="zero_after_masks_or_path";

    const int64_t ms = nowMs();
    if (mouse)
    {
        std::lock_guard<std::mutex> lk(g_mtx);

        const bool confirmingLoss = shotTargetState == TargetState::Waiting;
        const bool shotTargetPresent = shotTargetState == TargetState::Present || confirmingLoss;
        const bool inZone = trigger.trigger_enabled && !confirmingLoss &&
            shotTargetState != TargetState::Lost && triggerTarget.contains(cross);
        const bool repeatClick = trigger.trigger_enabled && g_trigger.acceptedClick() &&
            (canLatchClicks(trigger) || (confirmingLoss && detectionFrameFresh &&
             triggerMode == 0 && !trigger.trigger_weapon_switch31));

        const bool rightHotkey = std::any_of(
            hk.keys.begin(), hk.keys.end(),
            [](const std::string& k) { return k == "RightMouseButton"; });
        const bool scopeAllowed = !rightHotkey;
        // scopeMode 已在上面(切档判定)算过, 这里复用同一个值。

        {
            const bool switchCapable = trigger.trigger_weapon_switch31 &&
                mouse->supports(mouse_driver::kCapKeyboard);
            if (trigger.trigger_weapon_switch31 && !switchCapable &&
                !g_warnedSwitch31Unavailable)
            {
                std::cerr << "[Switch31] keyboard device unavailable; firing without weapon switch."
                          << std::endl;
                g_warnedSwitch31Unavailable = true;
            }
            if (!trigger.trigger_weapon_switch31 || switchCapable)
                g_warnedSwitch31Unavailable = false;

            const bool switchBusy = mouse->weaponSwitch31Busy() || ms < g_nextTriggerCycleMs;
            const bool switchPulse = switchCapable || g_pendingSwitch31.armed;
            const bool scopeActiveConfig = scopeAllowed && scopeMode > 0 && trigger.trigger_enabled;
            if (!scopeActiveConfig || !g_scope.engaged() || confirmingLoss || shotTargetState == TargetState::Lost) {
                g_scopeLatch.reset();
            }
            const bool latchHeld = g_scopeLatch.active() && !switchBusy;
            const bool shotZone = (inZone || latchHeld || g_trigger.holdingActive() || repeatClick) && !switchBusy;
            const bool scopeZone = shotZone;
            // The tap duration and scope settling delay are independent.
            const int scopeDelay = scopeMode == 1 ? trigger.trigger_fire_duration : 0;
            const int previousScopeMode = g_scope.mode();
            const auto scopeAct = g_scope.tick(scopeZone,
                                               scopeAllowed && trigger.trigger_enabled, scopeMode,
                                               scopeDelay, ms, trigger.trigger_delay_jitter_ms);
            if (previousScopeMode != scopeMode) {
                g_prearm.reset();
                g_scopeLatch.reset();
                if (g_trigger.reset()) completeShot(mouse);
            }
            if (scopeAct.release_right && !mouse->releaseRightButton())
                g_scope.retryTapRelease(ms);
            if (scopeAct.press_right)
            {
                if (mouse->pressRightButton())
                {
                    // 只在右键命令成功下发后记录开镜状态。
                    if (scopeMode == 1) g_scopeTapped = true;
                }
                else
                {
                    g_scopeLatch.reset();
                    const auto rollback = g_scope.forceRelease();
                    if (rollback.release_right) mouse->releaseRightButton();
                }
            }

            const bool scopeReady = g_scope.ready(scopeAllowed, scopeMode, scopeDelay, ms,
                                                  trigger.trigger_scope_delay_ms);
            if (scopeActiveConfig && g_scope.engaged() && !switchBusy) {
                if (inZone && triggerTarget.valid && !confirmingLoss &&
                    shotTargetState != TargetState::Lost && !g_trigger.pressed()) {
                    g_scopeLatch.arm(triggerTarget, ms);
                }
                if (g_scopeLatch.active()) {
                    const int disappearConfirmMs = std::max(trigger.trigger_flash_disappear_ms,
                                                            trigger.trigger_loss_delay_ms);
                    if (!g_scopeLatch.observe(detectionFrameFresh, triggerTarget, scopeReady,
                                              ms, disappearConfirmMs)) {
                        // 连续 >= 2 帧新画面未检出且达到消失确认时长：取消本次开火资格并释放开镜。
                        if (g_trigger.reset()) completeShot(mouse);
                        const auto rel = g_scope.forceRelease();
                        if (rel.release_right) mouse->releaseRightButton();
                    }
                }
            } else {
                g_scopeLatch.reset();
            }

            const bool scopeQualified = g_scopeLatch.qualified();
            const bool scopeWaiting = g_scopeLatch.active() && !scopeReady;
            if ((inZone || scopeWaiting) && !switchBusy && !scopeReady)
                s.trigger_reason = runtime::TriggerOverlayReason::ScopeWait;

            boss::AmTriggerFsm::Input tin;
            tin.in_zone = (inZone || scopeQualified || repeatClick) && !switchBusy;
            tin.force_start_delay = scopeQualified || switchPulse;
            tin.prerequisite_ready = scopeReady;
            tin.track_id = triggerTarget.valid ? triggerTarget.trackId
                : (g_scopeLatch.active() ? g_scopeLatch.snapshot().trackId : -1);
            tin.now_ms   = ms;
            tin.target_present = shotTargetPresent || g_scopeLatch.active();
            tin.fresh_frame = detectionFrameFresh;

            const auto shot = reconcilingRelease ? TriggerExecution{} :
                advanceTrigger(mouse, cfg, trigger, tin, switchPulse, shotZone, captureNs, detectedFrame.sequence);
            g_trigger_firing_hotkey.store(
                (trigger.trigger_enabled && g_trigger.pressed()) ? activeIdx : -1,
                std::memory_order_release);
            if (trigger.trigger_enabled &&
                (shotZone || scopeQualified) &&
                !switchBusy && scopeReady)
            {
                if (shot.sent)
                    s.trigger_reason = runtime::TriggerOverlayReason::Pressed;
                else if (shot.attempted)
                    s.trigger_reason = !shot.stopReady
                        ? runtime::TriggerOverlayReason::AutoStopWait
                        : mouse->weaponSwitch31Busy()
                            ? runtime::TriggerOverlayReason::SwitchBusy
                            : runtime::TriggerOverlayReason::DriverRejected;
                else if (g_trigger.pressed())
                    s.trigger_reason = runtime::TriggerOverlayReason::Pressed;
                else if (g_trigger.phase() == boss::TriggerPhase::Delay)
                    s.trigger_reason = runtime::TriggerOverlayReason::FirstShotDelay;
                else if (g_trigger.phase() == boss::TriggerPhase::Cooldown ||
                         g_trigger.phase() == boss::TriggerPhase::SwitchCooldown)
                    s.trigger_reason = runtime::TriggerOverlayReason::Cooldown;
            }
            if (shot.sent)
            {
                const auto latchedSnap = g_scopeLatch.snapshot();
                g_scopeLatch.reset();
                g_prearm.reset();
                const bool liveObserved = triggerTarget.valid && inZone;
                const bool observedShot = liveObserved || latchedSnap.active;
                const int shotClassId = liveObserved ? triggerTarget.classId
                    : (latchedSnap.active ? latchedSnap.classId : g_postShotTarget.classId());
                const control::Box shotBox = liveObserved ? triggerTarget.box : latchedSnap.box;
                notifyShot(shotClassId);
                if (observedShot) {
                    g_postShotTarget.arm(shotClassId, shotBox, captureNs > 0 ? captureNs : publishNs);
                    if (captureOnTrigger)
                        AutoCapture::notify_trigger(detectedFrame, std::move(triggerCaptureDetections), shotClassId);
                    if (triggerMode != 0) g_flashPost.shotSent(shotClassId, shotBox);
                }
                g_switch31IntervalMs = std::clamp(trigger.trigger_fire_interval, 0, 2000);
                g_pendingSwitch31.onPress(true, switchCapable,
                    trigger.trigger_switch31_delay_ms, shot.fireDuration, nowMs());
                // ★ 切枪档不再在这里 sleep + reset。旧写法在瞄准线程里
                //   sleep 一整个 max(20, 按住时长)，而且 g_trigger.reset() 直接
                //   跳过冷却阶段 —— 结果是每枪都卡住整条控制链（瞄准停摆 →
                //   目标/命中区丢失 → 打两枪就断），同时「冷却时间」设置完全
                //   不生效（节奏由切枪序列决定）。现在按住时长由状态机执行
                //   （切枪档至少 kSwitch31MinPressMs），松开路径（含丢框/松
                //   热键）都会调用 completeShot → finishSwitch31Shot，切枪
                //   依旧不会被截断。
            }
        }
    }
    else if (s.trigger_in_zone)
        s.trigger_reason = runtime::TriggerOverlayReason::NoDriver;
    runtime::publishAimOverlay(s);

    if (auto mouse = ensureMouse(); mouse && mouse->weaponSwitch31Busy())
    {
        g_target_aim_hotkey = -1;
        std::lock_guard<std::mutex> lk(g_mtx);
        if (g_controller) g_controller->reset();
        if (g_autoStop.continuous() && mouse->maskRealKeyboard(0))
            g_autoStop.reset();
        g_pidRuntime.path().reset();
        return false;
    }

    if (move_x == 0 && move_y == 0)
        return false;

    if (auto mouse = ensureMouse())
        mouse->sendRawMove(move_x, move_y, captureNs, aimNs);
    return true;
}

void reset()
{
    macros::DevicePause macroPause;
    std::lock_guard<std::recursive_mutex> outputLock(macros::outputMutex());
    runtime::FfCalibrationSession::instance().cancel("运行状态已重置，标定取消");
    g_wasCalibrating = false;
    g_crosshairHold.reset();
    g_classCrosshairHold.reset();
    g_controlPivotSource = runtime::CrosshairFrameHold::Source::Center;
    g_controlPivotSourceCode = 0;
    g_controlPivotAgeFrames = 0;
    g_target_aim_hotkey = -1;
    g_trigger_firing_hotkey.store(-1, std::memory_order_release);
    g_aim_delay_target_id = -1;
    g_aim_delay_started_ms = 0;
    g_aim_delay_ready = false;
    g_aim_delay_setting_ms = 0;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        if (g_controller)
            g_controller->reset();
        {
            std::lock_guard<std::mutex> blk(g_ballisticMtx);
            g_ballisticPlayback.resetPlayback();
        }
        g_appliedConfigSnapshot.reset();
        g_appliedConfigHotkey = -1;
        g_appliedConfigScope = false;
        g_appliedConfigUnlockY = false;
        g_pidRuntime.path().reset();
        g_triggerTargetSelector.reset();
        g_trigger.reset();
        g_prearm.reset();
        g_scopeLatch.reset();
        g_flashPost.reset();
        g_lastTriggerMode = 0;
        g_flashLastFrameNs = g_flashRequireCaptureNs = 0;
        g_scope.forceRelease();
        if (g_autoStop.active())
            if (auto mouse = ensureMouse()) mouse->maskRealKeyboard(0);
        g_autoStop.reset();
        g_first_tick = true;
        g_last_capture_ns = 0;
        g_pidRuntime.resetFeedback();
        g_frame_index = 0;
        g_last_active_hotkey = -1;
        g_hotkey_activated_ms = 0;
        g_last_tick = std::chrono::steady_clock::time_point{};
        g_scopeCtlLast = false;
        g_secondaryCtlLast = false;
        g_secondaryTriggerLast = false;
        g_scopeTapped = false;
        g_postShotTarget.reset();
        g_seamlessPrepared = false;
        g_nextTriggerCycleMs = 0;
        g_pendingSwitch31.cancel();
        g_warnedSwitch31Unavailable = false;
    }
    resetMouse();
}

void resetMouse()
{
    g_trigger_firing_hotkey.store(-1, std::memory_order_release);
    macros::notifyTriggerState(false);
    AutoCapture::set_trigger_active(false);
    std::lock_guard<std::recursive_mutex> outputLock(macros::outputMutex());
    runtime::FfCalibrationSession::instance().cancel("鼠标设备已重置，标定取消");
    std::lock_guard<std::mutex> stateLock(g_mtx);
    {
        std::lock_guard<std::mutex> blk(g_ballisticMtx);
        g_ballisticPlayback.resetPlayback();
    }
    g_flashPost.reset();
    g_flashLastFrameNs = g_flashRequireCaptureNs = 0;
    if (g_controller) g_controller->resetCompensation();
    g_pendingSwitch31.cancel();
    g_switch31Cycle = {};
    g_postShotTarget.reset();
    g_seamlessPrepared = false;
    g_nextTriggerCycleMs = 0;
    std::lock_guard<std::mutex> lk(g_mouse_mtx);
    if (g_mouse)
    {
        if (g_autoStop.active())
            g_mouse->maskRealKeyboard(0);
        g_mouse->restoreSeamlessStop();
        g_mouse->releaseLeftButton();
        g_mouse->releaseRightButton();
        g_mouse->clearQueuedMoves();
        g_mouse.reset();
    }
    g_leftOutput = {};
    g_autoStop.reset();
}

bool active()
{
    std::lock_guard<std::mutex> lk(g_mtx);
    return g_controller != nullptr;
}

int activeTargetHotkey()
{
    const int index = g_target_aim_hotkey.load();
    if (index < 0 || nowMs() - g_target_aim_updated_ms.load() > 100) return -1;
    return index;
}

bool prepareForMacro()
{
    std::lock_guard<std::recursive_mutex> outputLock(macros::outputMutex());
    g_target_aim_hotkey = -1;
    // A macro's short output pause must not restart an already completed aim delay.
    std::lock_guard<std::mutex> lock(g_mtx);
    auto mouse = ensureMouse();
    if (mouse && mouse->weaponSwitch31Busy()) return false;
    const bool left = g_trigger.reset();
    g_postShotTarget.reset();
    g_seamlessPrepared = false;
    macros::notifyTriggerState(false);
    AutoCapture::set_trigger_active(false);
    g_prearm.reset();
    g_scopeLatch.reset();
    g_flashPost.reset();
    g_flashLastFrameNs = g_flashRequireCaptureNs = 0;
    const auto scope = g_scope.forceRelease();
    bool leftReleased = true;
    if (mouse) {
        mouse->restoreSeamlessStop();
        mouse->suspendAutomaticMoves(true);
        if (left || g_leftOutput.pending()) leftReleased = g_leftOutput.release(*mouse);
        if (scope.release_right) mouse->releaseRightButton();
        if (g_autoStop.active()) mouse->maskRealKeyboard(0);
    }
    g_pendingSwitch31.cancel();
    g_autoStop.reset();
    g_pidRuntime.path().reset();
    {
        std::lock_guard<std::mutex> blk(g_ballisticMtx);
        g_ballisticPlayback.resetPlayback();
    }
    g_scopeTapped = false;
    if (!leftReleased && mouse) mouse->suspendAutomaticMoves(false);
    return leftReleased;
}

void finishMacroControl(bool moved)
{
    std::lock_guard<std::recursive_mutex> outputLock(macros::outputMutex());
    std::lock_guard<std::mutex> lock(g_mtx);
    // A macro move is outside the tracking feedback chain. Reacquire rather
    // than interpreting the displaced image as target velocity on resumption.
    if (g_controller) {
        if (moved) g_controller->reset();
        else g_controller->seedPidDerivativeAfterPause();
    }
    if (moved) g_first_tick = true;
    g_last_tick = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> mouseLock(g_mouse_mtx);
    if (g_mouse) {
        g_mouse->consumeMovementFeedback();
        g_mouse->suspendAutomaticMoves(false);
    }
}

void resetPidAxes(bool x, bool y)
{
    std::lock_guard<std::recursive_mutex> outputLock(macros::outputMutex());
    std::lock_guard<std::mutex> lock(g_mtx);
    if (g_controller) g_controller->resetPidAxes(x,y);
}

}
