#ifndef CONFIG_H
#define CONFIG_H

#include <algorithm>
#include <array>
#include <memory>
#include <map>
#include <optional>
#include <string>
#include <vector>

#include "control/recovered_pid.h"
#include "control/pid_parameters.h"
#include "control/world_types.h"
#include "control/aim_regions.h"
#include "macro/macro_config.h"
#include "lua/script_library.h"
#include "runtime/auto_flash_rules.h"
namespace crosshair { struct ReticleSelection; }

struct RecoilWeaponLink {
    bool enabled = true;
    std::vector<std::string> on, off, toggle;
    bool operator==(const RecoilWeaponLink&) const = default;
};

struct BallisticBinding {
    bool allKeys = false;
    std::string trigger;
    RecoilWeaponLink link{false};
    bool operator==(const BallisticBinding&) const = default;
};

struct BallisticStep {
    int waitMs = 0;
    int dx = 0;
    int dy = 0;
    bool operator==(const BallisticStep&) const = default;
};

struct AimpointRecoilProfile {
    static constexpr int MaxProfiles = 512;
    static constexpr size_t MaxPoints = 256;
    std::string name;
    double speed = 30.0;
    double maximum = 60.0;
    double angle = 0.0;
    bool resetOnTarget = false;
    std::string fireKey = "LeftMouseButton";
    std::vector<control::Vec2> curve;
    bool uniformTime = false; // Sampled points have equal time spacing. Hand-drawn paths use arc length.
    RecoilWeaponLink link; // Used only on a weapon in the shared list.
    std::vector<BallisticStep> steps; // Relative device counts following each wait.
};

enum class ClassBucket
{
    Delete = 0,
    Filter = 1,
    Aim = 2,
};

struct ClassFilterState
{
    int class_id = 0;
    std::string class_name;
    ClassBucket bucket = ClassBucket::Delete;
};

struct HotkeyAimClass
{
    int   class_id = 0;
    float y_offset = 0.5f;
    float y_offset_max = 0.5f;
    float min_conf = 0.0f;
    float x_offset = 0.5f;
    float x_offset_max = 0.5f;
    bool y_weakening_enabled = true;
    bool regions_override = false, regions_enabled = false;
    std::vector<control::AimRegion> regions = control::defaultAimRegions();
    int offset_mode = 0; // 0: box ratio, 1: pixels from box center (X right, Y up).
    double pixel_x_min = 0, pixel_x_max = 0, pixel_y_min = 0, pixel_y_max = 0;
    bool x_weakening_enabled = true;
};

// Ordered trigger target classes. Coordinates use the same box-relative
// convention as aim classes: X=0 is left, Y=1 is top. The hit zone is a
// rectangle centered on this point, sized as a percentage of the box.
struct TriggerAimClass
{
    int class_id = -1;
    float x_offset = 0.5f;
    float y_offset = 0.5f;
    int range_x_percent = 100;
    int range_y_percent = 100;
};

struct TriggerParams
{
    bool trigger_enabled = false;
    int trigger_fire_mode = -1; // AM: 0 smart click, 1 burst, 2 continuous, 3 smart continuous; -1 migrate
    int trigger_mode = 0; // 0 = existing, 1 = snap/fire/return, 2 = spin/search/fire
    double trigger_snap_px_per_count = 1.0;
    int trigger_snap_max_counts = 500;
    double trigger_snap_tolerance_px = 3.0;
    int trigger_snap_counts_per_second = 4000;
    int trigger_return_counts_per_second = 16000;
    int trigger_return_y_percent = 75;
    int trigger_spin_counts_per_turn = 2400;
    int trigger_spin_step_degrees = 90;
    int trigger_spin_step_ms = 40;
    int trigger_spin_hold_ms = 300;
    int trigger_spin_counts_per_second = 5000;
    int trigger_spin_turns = 1;
    int trigger_snap_fire_hold_ms = 30;
    int trigger_snap_cooldown_ms = 200;
    int trigger_flash_disappear_ms = 80;
    int trigger_fire_delay = 0;
    int trigger_reaction_delay_ms = 0;
    bool trigger_prearm_enabled = false;
    int trigger_prearm_expand_percent = 50;
    int trigger_fire_duration = 0;
    int trigger_fire_interval = 200;
    int trigger_y_percent = 100;
    int trigger_delay_jitter_ms = 0;
    int trigger_duration_jitter_ms = 0;
    int trigger_interval_jitter_ms = 0;
    int trigger_click_gap_ms = -1;
    int trigger_click_gap_jitter_ms = -1;
    bool trigger_click_until_release = false;
    int trigger_switch_cooldown_ms = 0;
    int trigger_auto_scope = 0;
    int trigger_scope_delay_ms = 0;
    int trigger_auto_stop = 0;
    int trigger_stop_before_ms = 0;
    int trigger_stop_after_ms = 60;
    int trigger_stop_restore_ms = 60;
    bool trigger_weapon_switch31 = false;
    int trigger_switch31_delay_ms = 50;
    int trigger_switch31_step_ms = 20;
    int trigger_loss_delay_ms = 20;
    int trigger_priority_mode = 0;  // 0 = 先到先打 (HitFirst), 1 = 严格高优 (Strict)
    int trigger_min_zone_px = 4;    // 命中区最小像素兜底 (宽/高下限, 0 关闭)
    int trigger_confirm_frames = 1; // 连续命中确认帧数 (1..5)
    int trigger_burst_count = 3;    // 爆发模式单轮连发数 (1..10)
};

struct CrosshairColorProfileConfig
{
    std::string name = "Red-Low";
    bool enabled = true;
    bool exact_hsv = false;
    int h_low = 0;
    int h_high = 10;
    int s_min = 120;
    int s_max = 255;
    int v_min = 120;
    int v_max = 255;
};

struct CrosshairProfileConfig
{
    int crosshair_algorithm = 0; // 0: optical float, 1: optical integer, 2: legacy saliency, 3: nearest contour, 4: fast components
    bool crosshair_full_range = false;
    bool crosshair_template_enabled = false;
    std::string crosshair_template_ids;
    double crosshair_template_scale = 1.0;
    std::shared_ptr<const crosshair::ReticleSelection> crosshair_reticles;
    bool crosshair_optimization_enabled = false;
    int crosshair_rect_w = 40;
    int crosshair_rect_h = 40;
    int crosshair_offset_y = 0;
    double crosshair_max_deviation_x_percent = 50.0;
    double crosshair_max_deviation_y_percent = 50.0;
    int crosshair_activation_delay_ms = 0;
    bool crosshair_force_new_result = true;
    bool crosshair_require_same_frame = true;
    int crosshair_cache_frames = 3;
    bool crosshair_frequency_enabled = false;
    double crosshair_frequency_multiplier = 1.0;
    int crosshair_min_pixel_count = 4;
    int crosshair_close_radius = 1;
    std::vector<CrosshairColorProfileConfig> crosshair_colors;

    // 类别替代（模型准星）参数：按热键独立配置，未配置时回退全局默认。
    int crosshair_class_id = -1;
    double crosshair_class_offset_x = 0.0;
    double crosshair_class_offset_y = 0.0;
    double crosshair_class_min_conf = 0.0;
    int crosshair_class_fov_w = 0;
    int crosshair_class_fov_h = 0;
    bool crosshair_class_color_enhance = false;
};

struct HotkeyProfile
{
    bool enabled = true;
    std::string name = "Aim";
    std::string group = u8"默认";
    std::vector<std::string> keys;
    bool keys_chord = false; // Require both configured keys at the same time.
    std::string enable_toggle_key; // Legacy field name: mutually exclusive profile selector, never toggles off.
    std::string activation_key; // Select this whole profile among identical bindings.
    bool activation_selected = false;
    std::string ballistic_plan;
    std::optional<bool> ballistic_aim_mode; // Unset in older profiles, where a bound plan supplies the default.
    std::map<std::string, BallisticBinding> ballistic_bindings;

    int fovX = 106;
    int fovY = 74;
    bool block_hotkey = false;
    bool block_second_key_only = false;
    int recoil_profile = 0; // Manually selected / edited weapon. Older files used -1 for global.
    std::map<std::pair<int,int>, AimpointRecoilProfile> recoilOverrides; // {weapon, class}. Class -1 is this weapon's default for this hotkey.
    const AimpointRecoilProfile& recoilForClass(int id, int weapon = 0, const AimpointRecoilProfile* base = nullptr) const {
        auto it = recoilOverrides.find({weapon,id});
        if (it == recoilOverrides.end()) it = recoilOverrides.find({weapon,-1});
        static const AimpointRecoilProfile initial;
        return it != recoilOverrides.end() ? it->second : base ? *base : initial;
    }
    bool mask_x = false;
    bool mask_y = false; // Block physical mouse input only while actively aiming at a target.
    int mask_delay_ms = 0; // Delay physical XY masking after active aiming begins.
    bool unlock_x = false; // Disable automatic aiming on this axis.
    bool unlock_y = false;
    bool auto_flash_enabled = true; // Per-profile permission; global master still applies.
    int unlock_y_delay_ms = 0; // Begin automatic Y unlock after target and hotkey overlap.
    int aim_delay_ms = 0; // Wait after both the hotkey and a valid target are present.
    int target_switch_delay_ms = 0;

    std::vector<HotkeyAimClass> aim_classes;
    std::vector<TriggerAimClass> trigger_classes;

    bool crosshair_profile_configured = false;
    CrosshairProfileConfig crosshair;
    bool crosshair_detect_enabled = false;
    bool class_crosshair_enabled = false;
    bool laser_detect_enabled = false;
    bool aimpoint_recoil_enabled = false;
    bool head_body_fusion_enabled = true; // Global master still applies.
    bool y_weakening_enabled = false;
    double y_weakening_top_percent = 100.; // 0=bottom, 100=top.
    double y_weakening_bottom_percent = 0.;
    double y_weakening_return_strength = .25;
    bool x_weakening_enabled = false;
    double x_weakening_left_percent = 0., x_weakening_right_percent = 100.;
    double x_weakening_return_strength = .25;
    std::array<bool, 3> world_distance_aim_allowed{true, true, true};

    // Separate recovered-controller parameters. Legacy ctl_* gains have a
    // different dt-dependent meaning and must never be read as these gains.
    control::RecoveredPidConfig recovered_pid = []{ control::RecoveredPidConfig p; p.algorithm=int(control::PidAlgorithm::ClassicTest); return p; }();
    // Explicit, persistent selection: each key always selects the same set.
    std::string primary_select_key = "Key1";
    std::string secondary_select_key = "Key2";
    control::RecoveredPidConfig recovered_secondary_pid = []{ control::RecoveredPidConfig p; p.algorithm=int(control::PidAlgorithm::ClassicTest); return p; }();
    control::RecoveredPidConfig recovered_scope_pid = []{ control::RecoveredPidConfig p; p.algorithm=int(control::PidAlgorithm::ClassicTest); return p; }();
    std::array<control::PidParameterBank,3> pid_parameters; // default / secondary / scoped

    bool  dynamic_fov_enabled  = false;
    int dynamic_fov_size = 40;
    int dynamic_fov_shrink_ms = 200;
    int dynamic_fov_expand_ms = 120;

    double ctl_y_offset = 0.5;
    double ctl_y_offset_max = 0.5;
    double ctl_x_offset = 0.5;
    double ctl_x_offset_max = 0.5;
    int ctl_offset_mode = 0;
    double ctl_pixel_x_min = 0, ctl_pixel_x_max = 0, ctl_pixel_y_min = 0, ctl_pixel_y_max = 0;

    bool ctl_enabled = false;

    int ctl_random_seed = 0;
    bool ctl_nearest_y = false;
    int ctl_aim_motion_mode = 0;
    double ctl_aim_motion_speed_percent = 25.0;
    bool ctl_region_class_mode = false;
    int ctl_region_head_class = -1, ctl_region_body_class = -1;
    int ctl_region_switch_delay_ms = 0;
    double ctl_region_switch_speed_percent = 100.;
    bool ctl_regions_enabled = false;
    std::vector<control::AimRegion> ctl_regions = control::defaultAimRegions();

    int scope_ctl_enabled = 0;

    bool trigger_enabled = false;
    int trigger_fire_mode = -1; // AM: 0 smart click, 1 burst, 2 continuous, 3 smart continuous; -1 migrate
    int trigger_mode = 0;
    double trigger_snap_px_per_count = 1.0;
    int trigger_snap_max_counts = 500;
    double trigger_snap_tolerance_px = 3.0;
    int trigger_snap_counts_per_second = 4000;
    int trigger_return_counts_per_second = 16000;
    int trigger_return_y_percent = 75;
    int trigger_spin_counts_per_turn = 2400;
    int trigger_spin_step_degrees = 90;
    int trigger_spin_step_ms = 40;
    int trigger_spin_hold_ms = 300;
    int trigger_spin_counts_per_second = 5000;
    int trigger_spin_turns = 1;
    int trigger_snap_fire_hold_ms = 30;
    int trigger_snap_cooldown_ms = 200;
    int trigger_flash_disappear_ms = 80;
    int  trigger_fire_delay = 0;
    int  trigger_reaction_delay_ms = 0;
    bool trigger_prearm_enabled = false;
    int trigger_prearm_expand_percent = 50;
    int  trigger_fire_duration = 0;
    int  trigger_fire_interval = 200;
    int  trigger_y_percent = 100;
    int  trigger_delay_jitter_ms    = 0;
    int  trigger_duration_jitter_ms = 0;
    int  trigger_interval_jitter_ms = 0;
    int trigger_click_gap_ms = -1;
    int trigger_click_gap_jitter_ms = -1;
    bool trigger_click_until_release = false;
    int  trigger_switch_cooldown_ms = 0;
    int  trigger_auto_scope = 0;
    int  trigger_scope_delay_ms = 0;
    int  trigger_auto_stop = 0;
    int  trigger_stop_before_ms = 0;
    int  trigger_stop_after_ms = 60;
    int  trigger_stop_restore_ms = 60;
    bool trigger_weapon_switch31 = false;
    int  trigger_switch31_delay_ms = 50;
    int  trigger_switch31_step_ms = 20; // 旧配置兼容；切枪按键时长与间隔固定 20ms
    bool secondary_trigger_custom = false;
    int trigger_loss_delay_ms = 20;
    int trigger_priority_mode = 0;  // 0 = 先到先打 (HitFirst), 1 = 严格高优 (Strict)
    int trigger_min_zone_px = 4;    // 命中区最小像素兜底 (宽/高下限, 0 关闭)
    int trigger_confirm_frames = 1; // 连续命中确认帧数 (1..5)
    int trigger_burst_count = 3;    // 爆发模式单轮连发数 (1..10)
    TriggerParams secondary_trigger{};

    int   aim_path_mode = 0;
    int   aim_path_influence = 25;
    float aim_path_bezier_cx1 = 0.30f;
    float aim_path_bezier_cy1 = 0.00f;
    float aim_path_bezier_cx2 = 0.70f;
    float aim_path_bezier_cy2 = 0.00f;
    double aim_path_random_amplitude = 0.12;
    float aim_path_wind_gravity   = 5.0f;
    float aim_path_wind_wind      = 2.0f;
    float aim_path_wind_step      = 10.0f;
    float aim_path_wind_distance  = 8.0f;
    int   aim_path_wind_threshold = 10;
    std::shared_ptr<const std::vector<float>> aim_path_custom_samples;
    bool aim_path_neural_trained = false;
    std::array<float, 25> aim_path_neural_weights{};
    int aim_path_neural_examples = 0;
    float aim_path_neural_validation_rmse = 0.0f;
    float aim_path_neural_validation_p95 = 0.0f;
    float aim_path_neural_slope_variation = 0.0f;

};

enum class HotkeyAimSource { Center, Crosshair, Laser, Ballistic, ClassCrosshair };

inline HotkeyAimSource aimSourceOf(const HotkeyProfile& hotkey)
{
    if (hotkey.ballistic_aim_mode.value_or(false)) return HotkeyAimSource::Ballistic;
    if (hotkey.class_crosshair_enabled) return HotkeyAimSource::ClassCrosshair;
    if (hotkey.crosshair_detect_enabled) return HotkeyAimSource::Crosshair;
    if (hotkey.laser_detect_enabled) return HotkeyAimSource::Laser;
    if (!hotkey.ballistic_aim_mode.has_value() &&
        (!hotkey.ballistic_plan.empty() ||
         std::any_of(hotkey.ballistic_bindings.begin(), hotkey.ballistic_bindings.end(),
                     [](const auto& entry) { return entry.second.link.enabled; })))
        return HotkeyAimSource::Ballistic;
    return HotkeyAimSource::Center;
}

inline void setAimSource(HotkeyProfile& hotkey, HotkeyAimSource source)
{
    hotkey.crosshair_detect_enabled = source == HotkeyAimSource::Crosshair;
    hotkey.class_crosshair_enabled = source == HotkeyAimSource::ClassCrosshair;
    hotkey.laser_detect_enabled = source == HotkeyAimSource::Laser;
    hotkey.ballistic_aim_mode = source == HotkeyAimSource::Ballistic;
}

namespace hotkey_pid {
inline control::RecoveredPidConfig& active(HotkeyProfile& h,int bank){return bank==2?h.recovered_scope_pid:bank==1?h.recovered_secondary_pid:h.recovered_pid;}
inline const control::RecoveredPidConfig& active(const HotkeyProfile& h,int bank){return bank==2?h.recovered_scope_pid:bank==1?h.recovered_secondary_pid:h.recovered_pid;}
inline bool assign(HotkeyProfile& h,int bank,const control::RecoveredPidConfig& candidate){
    auto& p=active(h,bank);auto& store=h.pid_parameters[std::clamp(bank,0,2)];
    const bool changed=control::cleanPidAlgorithm(candidate.algorithm)!=control::cleanPidAlgorithm(p.algorithm);
    if(changed)p=store.select(p,candidate.algorithm);else{p=candidate;control::enforceBallisticGains(p);store.remember(p);}
    return changed;
}
inline control::PidParameterBank snapshot(const HotkeyProfile& h,int bank){auto result=h.pid_parameters[std::clamp(bank,0,2)];result.remember(active(h,bank));return result;}
// Old ID 0 remains stored for compatibility. Promote the saved test parameters
// (or the seeded old values when no test bank existed), without overwriting either.
inline void promoteClassic(HotkeyProfile& h){
    for(int i=0;i<3;++i){auto& p=active(h,i);auto& saved=h.pid_parameters[i];saved.remember(p);
        if(p.algorithm==int(control::PidAlgorithm::Classic))p=saved.algorithms[int(control::PidAlgorithm::ClassicTest)];
    }
}
inline void promoteRetired(HotkeyProfile& h){
    for(int i=0;i<3;++i){auto& p=active(h,i);
        const int next=control::runnablePidAlgorithm(p.algorithm);
        if(next!=p.algorithm)p=h.pid_parameters[i].select(p,next);
    }
}

}

inline TriggerParams triggerParamsOf(const HotkeyProfile& hk)
{
    TriggerParams p;
    p.trigger_enabled = hk.trigger_enabled;
    p.trigger_fire_mode = hk.trigger_fire_mode;
    p.trigger_mode = hk.trigger_mode;
    p.trigger_snap_px_per_count = hk.trigger_snap_px_per_count;
    p.trigger_snap_max_counts = hk.trigger_snap_max_counts;
    p.trigger_snap_tolerance_px = hk.trigger_snap_tolerance_px;
    p.trigger_snap_counts_per_second = hk.trigger_snap_counts_per_second;
    p.trigger_return_counts_per_second = hk.trigger_return_counts_per_second;
    p.trigger_return_y_percent = hk.trigger_return_y_percent;
    p.trigger_spin_counts_per_turn = hk.trigger_spin_counts_per_turn;
    p.trigger_spin_step_degrees = hk.trigger_spin_step_degrees;
    p.trigger_spin_step_ms = hk.trigger_spin_step_ms;
    p.trigger_spin_hold_ms = hk.trigger_spin_hold_ms;
    p.trigger_spin_counts_per_second = hk.trigger_spin_counts_per_second;
    p.trigger_spin_turns = hk.trigger_spin_turns;
    p.trigger_snap_fire_hold_ms = hk.trigger_snap_fire_hold_ms;
    p.trigger_snap_cooldown_ms = hk.trigger_snap_cooldown_ms;
    p.trigger_flash_disappear_ms = hk.trigger_flash_disappear_ms;
    p.trigger_fire_delay = hk.trigger_fire_delay;
    p.trigger_reaction_delay_ms = hk.trigger_reaction_delay_ms;
    p.trigger_prearm_enabled = hk.trigger_prearm_enabled;
    p.trigger_prearm_expand_percent = hk.trigger_prearm_expand_percent;
    p.trigger_fire_duration = hk.trigger_fire_duration;
    p.trigger_fire_interval = hk.trigger_fire_interval;
    p.trigger_y_percent = hk.trigger_y_percent;
    p.trigger_delay_jitter_ms = hk.trigger_delay_jitter_ms;
    p.trigger_duration_jitter_ms = hk.trigger_duration_jitter_ms;
    p.trigger_interval_jitter_ms = hk.trigger_interval_jitter_ms;
    p.trigger_click_gap_ms = hk.trigger_click_gap_ms;
    p.trigger_click_gap_jitter_ms = hk.trigger_click_gap_jitter_ms;
    p.trigger_click_until_release = hk.trigger_click_until_release;
    p.trigger_switch_cooldown_ms = hk.trigger_switch_cooldown_ms;
    p.trigger_auto_scope = hk.trigger_auto_scope;
    p.trigger_scope_delay_ms = hk.trigger_scope_delay_ms;
    p.trigger_auto_stop = hk.trigger_auto_stop;
    p.trigger_stop_before_ms = hk.trigger_stop_before_ms;
    p.trigger_stop_after_ms = hk.trigger_stop_after_ms;
    p.trigger_stop_restore_ms = hk.trigger_stop_restore_ms;
    p.trigger_weapon_switch31 = hk.trigger_weapon_switch31;
    p.trigger_switch31_delay_ms = hk.trigger_switch31_delay_ms;
    p.trigger_switch31_step_ms = hk.trigger_switch31_step_ms;
    p.trigger_loss_delay_ms = hk.trigger_loss_delay_ms;
    p.trigger_priority_mode = hk.trigger_priority_mode;
    p.trigger_min_zone_px = hk.trigger_min_zone_px;
    p.trigger_confirm_frames = hk.trigger_confirm_frames;
    p.trigger_burst_count = hk.trigger_burst_count;
    return p;
}

inline void applyTriggerParams(HotkeyProfile& hk, const TriggerParams& p)
{
    hk.trigger_enabled = p.trigger_enabled;
    hk.trigger_fire_mode = p.trigger_fire_mode;
    hk.trigger_mode = p.trigger_mode;
    hk.trigger_snap_px_per_count = p.trigger_snap_px_per_count;
    hk.trigger_snap_max_counts = p.trigger_snap_max_counts;
    hk.trigger_snap_tolerance_px = p.trigger_snap_tolerance_px;
    hk.trigger_snap_counts_per_second = p.trigger_snap_counts_per_second;
    hk.trigger_return_counts_per_second = p.trigger_return_counts_per_second;
    hk.trigger_return_y_percent = p.trigger_return_y_percent;
    hk.trigger_spin_counts_per_turn = p.trigger_spin_counts_per_turn;
    hk.trigger_spin_step_degrees = p.trigger_spin_step_degrees;
    hk.trigger_spin_step_ms = p.trigger_spin_step_ms;
    hk.trigger_spin_hold_ms = p.trigger_spin_hold_ms;
    hk.trigger_spin_counts_per_second = p.trigger_spin_counts_per_second;
    hk.trigger_spin_turns = p.trigger_spin_turns;
    hk.trigger_snap_fire_hold_ms = p.trigger_snap_fire_hold_ms;
    hk.trigger_snap_cooldown_ms = p.trigger_snap_cooldown_ms;
    hk.trigger_flash_disappear_ms = p.trigger_flash_disappear_ms;
    hk.trigger_fire_delay = p.trigger_fire_delay;
    hk.trigger_reaction_delay_ms = p.trigger_reaction_delay_ms;
    hk.trigger_prearm_enabled = p.trigger_prearm_enabled;
    hk.trigger_prearm_expand_percent = p.trigger_prearm_expand_percent;
    hk.trigger_fire_duration = p.trigger_fire_duration;
    hk.trigger_fire_interval = p.trigger_fire_interval;
    hk.trigger_y_percent = p.trigger_y_percent;
    hk.trigger_delay_jitter_ms = p.trigger_delay_jitter_ms;
    hk.trigger_duration_jitter_ms = p.trigger_duration_jitter_ms;
    hk.trigger_interval_jitter_ms = p.trigger_interval_jitter_ms;
    hk.trigger_click_gap_ms = p.trigger_click_gap_ms;
    hk.trigger_click_gap_jitter_ms = p.trigger_click_gap_jitter_ms;
    hk.trigger_click_until_release = p.trigger_click_until_release;
    hk.trigger_switch_cooldown_ms = p.trigger_switch_cooldown_ms;
    hk.trigger_auto_scope = p.trigger_auto_scope;
    hk.trigger_scope_delay_ms = p.trigger_scope_delay_ms;
    hk.trigger_auto_stop = p.trigger_auto_stop;
    hk.trigger_stop_before_ms = p.trigger_stop_before_ms;
    hk.trigger_stop_after_ms = p.trigger_stop_after_ms;
    hk.trigger_stop_restore_ms = p.trigger_stop_restore_ms;
    hk.trigger_weapon_switch31 = p.trigger_weapon_switch31;
    hk.trigger_switch31_delay_ms = p.trigger_switch31_delay_ms;
    hk.trigger_switch31_step_ms = p.trigger_switch31_step_ms;
    hk.trigger_loss_delay_ms = p.trigger_loss_delay_ms;
    hk.trigger_priority_mode = p.trigger_priority_mode;
    hk.trigger_min_zone_px = p.trigger_min_zone_px;
    hk.trigger_confirm_frames = p.trigger_confirm_frames;
    hk.trigger_burst_count = p.trigger_burst_count;
}

inline constexpr int kFixedMaxDetections = 20;

struct JanusDeviceConfig
{
    // ── Janus（YD-WCHV4X7-KIT-002 自研固件）──
    // Explicit selection; retain both endpoints when switching transport.
    std::string janus_transport = "serial"; // serial / udp
    std::string janus_ip = "192.168.7.2";
    int janus_ip_port = 17890;
    std::string janus_port = "";
    int janus_baudrate = 6000000;

    // ── Janus 板子侧参数（"透传 / 8K 的调度"）──
    // 这些值保存在上位机；用户点击应用，或启用 janus_apply_on_connect 后才下发，
    // 所以界面上改完不用手动同步 —— 除非你把自动下发关了。
    // 注意：板子自己不保存这些（除非显式点"存进板子"写 Flash）。
    int  janus_pass_mode = 0;           // 0 键鼠都透传 / 1 只键盘 / 2 只鼠标 / 3 都不透传
    // 工作模式：0 性能模式（8K 合并，描述符可改写） / 1 透传模式（描述符保真，节奏跟随真设备）
    // ★ 切换会改描述符 → 被控机重新枚举（约 20ms 断流），所以**只能在游戏外切**
    int  janus_mode = 0;
    std::string janus_gamepad_config;
    int janus_mode_hotkey = 0;
    bool janus_pause_aim_when_swapped = false;
    int  janus_rate = 3;                // 0=1K 1=2K 2=4K 3=8K
    int  janus_smooth = 0;              // 1 = 开启轨迹细分（会引入额外延迟，默认关）
    int  janus_smooth_steps = 4;        // 细分步数 1..16
    int  janus_smooth_maxstep = 8;      // 细分时单周期单轴最大步长（像素）
    int  janus_identity_clone = 1;      // Clone by default; an explicitly saved 0 keeps the local identity.
    int  janus_inject_timeout_ms = 500; // 断连保护：静默这么久就停注入（0 = 关闭）
    int  janus_kbd_hold_ms = 2000;      // 注入键盘卡键保护（0 = 关闭）
    int  janus_apply_on_connect = 0;    // Optional auto-apply; default connection only verifies the board.
};

struct SecondaryBoxConfig : JanusDeviceConfig
{
    bool enabled = false;
    std::string method = "JANUS";
    std::string port;
    int baud = 6000000;
    std::string ip = "192.168.2.88";
    int udp_port = 8888;
    std::string uuid = "12345";
    int monitor_port = 1234;
    int key = 88;
};

class Config : public CrosshairProfileConfig, public JanusDeviceConfig
{
public:
    std::string capture_device;
    std::string capture_source = "device"; // device | udp | tcp | ndi | l2 | dxgi | wgc | win32
    std::string capture_wgc_target;
    std::string capture_device_api = "mf"; // mf | dshow | hws
    std::string capture_stream_url;
    std::string capture_ndi_source;
    std::string capture_l2_device;
    // DXGI desktop capture: the monitor's device name (e.g. \\.\DISPLAY1); empty = primary monitor.
    std::string capture_dxgi_output;
    std::string capture_format;
    int  capture_width  = 0;
    int  capture_height = 0;
    int  capture_fps    = 0;
    bool capture_gpu_decode = true;
    bool capture_nv12_direct = true;
    bool crosshair_inference_overlap = true;

    int detection_resolution = 320;
    bool adaptive_inference_size = false;
    bool circle_mask = false;

    SecondaryBoxConfig secondary_box;
    bool janus_auto_reconnect = true;
    std::string input_method = "MAKCU";
    int makcu_baudrate = 115200;
    std::string makcu_port = "COM0";
    int makcu_new_baudrate = 6000000;
    std::string makcu_new_port = "COM0";
    // 第二台 MAKCUNEW(键盘那台)。
    //
    // 本项目部署是两块独立硬件: 一块接游戏机+鼠标, 一块接游戏机+键盘。
    // 位移/按键/滚轮走 makcu_new_port, 键盘(tapKey)与自动急停的屏蔽命令走这一台。
    //
    // 留空表示"没有第二台", 此时键盘动作回落到第一台, 行为与旧版完全一致
    // (单硬件同时插键鼠的场景仍然可用)。
    int makcu_new_baudrate_kbd = 6000000;
    std::string makcu_new_port_kbd = "";
    std::string kmbox_net_ip = "192.168.2.88";
    std::string kmbox_net_port = "6234";
    std::string kmbox_net_uuid = "12345";
    std::string ferrum_port = "";
    int ferrum_baudrate = 3000000;
    std::string cpbox_port;
    // P&A PRO: 设备上独立的控制串口(P&A Native Command + Compact Binary Frame)。
    // 波特率只支持 115200 / 500000 / 1000000 / 2000000 / 4000000 / 8000000。
    std::string pna_port;
    int pna_baudrate = 115200;
    std::string dhzbox_ip = "192.168.2.88";
    int dhzbox_port = 8888;
    int dhzbox_key = 88;
    std::string cat_ip = "192.168.7.1";
    int cat_port = 8888;
    std::string cat_uuid = "";
    int cat_monitor_port = 1234;

    std::string backend = "TRT";
    std::string ai_model = "sunxds_0.5.6.engine";
    float confidence_threshold = 0.15f;
    float nms_threshold = 0.50f;
    int max_detections = kFixedMaxDetections;
    bool  small_target_enabled = false;
    float small_target_area_frac = 0.012f;
    float small_target_confidence = 0.06f;
    bool fixed_input_size = false;

    // ── 引擎精度 (导出 .engine 时生效; 改完必须删掉旧 .engine 重新导出) ──────
    //   "fp16" : 现状, 默认。网络 IO 钉成 kHALF, 关 TF32。
    //   "int8" : TensorRT 隐式量化 + 熵校准 (IInt8EntropyCalibrator2)。
    //            Turing(sm_75) 有 INT8 tensor core, 吞吐约为 FP16 的 2 倍,
    //            代价是需要校准图集, 且量化误差对小目标最敏感 —— 必须实测精度。
    //   ⚠ FP8 不在选项里: 它需要 Ada(sm_89)/Hopper(sm_90)+, sm_75 硬件不支持。
    std::string engine_precision = "fp16";
    std::string int8_calib_dir   = "calib";  // 校准图目录(相对 exe 目录或绝对路径)
    int         int8_calib_images = 200;     // 最多使用多少张 (1..2000)
    // 注意: 没有"校准批大小"这个键 —— 本工程的网络是固定 batch=1 的
    // (优化 profile 写死 Dims4{1,3,H,W}), TensorRT 要求校准批大小与网络 batch
    // 维一致, 所以它恒为 1, 不暴露成可调参数。

    bool use_cuda_graph = true;
    bool use_spin_wait_sync = false;
    int spin_wait_timeout_ms = 50;

    bool use_process_boost = false;
    bool use_mmcss = false;
    std::string mmcss_task_name = "Games";

    int gpuMemoryReserveMB = 2048;
    bool enableGpuExclusiveMode = true;
    int cpuCoreReserveCount = 0;
    int systemMemoryReserveMB = 0;

    bool show_window = true;
    bool show_preview_status_text = true;
    bool show_deadzone = false, show_percent_deadzone = false;
    bool show_fps = false;

    bool replay_record_enabled = false;
    int  replay_seconds = 10;
    float replay_playback_speed = 0.25f;
    std::vector<std::string> screenshot_button;
    int screenshot_delay = 500;
    bool verbose = false;

    bool   auto_capture_enabled    = false;
    bool   auto_capture_trigger_only = false;
    bool   auto_capture_aim_only = false;
    std::string auto_capture_format = "jpg";
    int auto_capture_quality = 92;
    bool   auto_capture_use_high   = true;
    float  auto_capture_high_conf  = 0.85f;
    bool   auto_capture_use_low    = false;
    float  auto_capture_low_conf   = 0.30f;
    float  auto_capture_min_conf   = 0.10f; // 识别采集置信度下限（仅对“识别到目标时采集”生效）
    float  auto_capture_max_conf   = 0.50f; // 识别采集置信度上限（高于此值跳过，过滤高置信重复图）
    bool   auto_capture_on_detection = true;
    bool   auto_capture_any_detection = true;
    int    auto_capture_cooldown_ms = 200;
    std::vector<std::string> auto_capture_force_keys;
    bool auto_capture_force_all = false;
    bool disk_logs_enabled = false;
    bool optic_auto_enabled = true;
    bool optic_ads_key_enabled = false;
    bool optic_ads_key_toggle = false;
    std::string optic_ads_key = "RightMouseButton";
    bool optic_zoom_listener_enabled = false;
    std::string optic_zoom_key;
    std::string optic_zoom_reset_key;
    std::string auto_capture_output_dir = "screenshots/auto";
    bool   auto_capture_save_label = true;
    bool auto_capture_profile_subdir = true;
    bool auto_capture_date_subdir = true;
    std::vector<int> auto_capture_excluded_classes;
    // Auto flash: locked target box area as a percentage of the detection frame.
    bool auto_flash_enabled = false;
    // 全局阈值 = 「任意类别」兜底行的值（旧配置直接沿用）。
    double auto_flash_area_percent = 5.0;
    int auto_flash_mode = 0; // 0: area percentage, 1: world-model metres.
    double auto_flash_distance_meters = 50.0;
    std::vector<runtime::AutoFlashRule> auto_flash_distance_rules;
    // 按瞄准类别单独设的阈值；命中的类别没有专档时回落到上面那个全局值。
    std::vector<runtime::AutoFlashRule> auto_flash_rules;
    std::string auto_flash_key;
    int auto_flash_press_ms = 40;
    int auto_flash_cooldown_ms = 250;
    int auto_flash_confirmation_ms = 0;

    std::vector<ClassFilterState> class_filters;
    bool head_body_fusion_enabled = false;
    int head_body_head_class_id = -1;
    int head_body_body_class_id = -1;

    // ── 全局选靶与稳定器 (独立于热键的视觉目标感知层) ────────────────────────
    double target_hysteresis_ratio   = 1.3;
    double target_max_distance_px    = 0.0;
    control::WorldSettings world;

    double aimpoint_recoil_speed_px_s = 30.0;
    double aimpoint_recoil_max_px = 60.0;
    double aimpoint_recoil_angle_deg = 0.0;
    bool aimpoint_recoil_reset_on_target = false;
    std::string aimpoint_recoil_fire_key = "LeftMouseButton";
    std::vector<control::Vec2> aimpoint_recoil_curve;
    std::vector<AimpointRecoilProfile> aimpoint_recoil_profiles;
    std::map<std::string, AimpointRecoilProfile> ballistic_builtin_edits;
    int aimpoint_recoil_active_profile = 0;
    bool recoil_global_enabled = false;
    bool recoil_require_aim_trigger = false;
    std::string recoil_global_input = "LeftMouseButton";
    std::string recoil_builtin_path;
    bool recoil_global_all_keys = true;
    bool recoil_link_enabled = false, recoil_link_master_active = true, recoil_link_armed = true, recoil_link_paused = false;
    std::string recoil_master_on, recoil_master_off;
    std::vector<std::string> recoil_pause_keys;
    int recoilWeapon(const HotkeyProfile& hk, bool live) const {
        const int id = (live && recoil_link_enabled) || hk.recoil_profile < 0 ? aimpoint_recoil_active_profile : hk.recoil_profile;
        return id > 0 && size_t(id) <= aimpoint_recoil_profiles.size() ? id : 0;
    }
    const AimpointRecoilProfile& recoilSettings(const HotkeyProfile& hk, int weapon, int classId) const {
        return hk.recoilForClass(classId, weapon, weapon > 0 && size_t(weapon) <= aimpoint_recoil_profiles.size()
            ? &aimpoint_recoil_profiles[weapon-1] : nullptr);
    }
    const AimpointRecoilProfile* activeAimpointRecoilProfile() const {
        return aimpoint_recoil_active_profile > 0 &&
               static_cast<size_t>(aimpoint_recoil_active_profile) <= aimpoint_recoil_profiles.size()
            ? &aimpoint_recoil_profiles[aimpoint_recoil_active_profile - 1] : nullptr;
    }

    // FF 自动标定：可选的“标定启动键”。在标定窗口按下这个键等同于点一次
    // 「开始标定」，之后再按住该档的瞄准热键才开始采样。留空表示未设置。
    std::string ff_calibration_key;

    int laser_rect_w = 160, laser_rect_h = 240;
    int laser_center_x = 160, laser_center_y = 200;
    int laser_target_center_x = 160, laser_target_center_y = 160;
    int laser_target_rect_w = 60, laser_target_rect_h = 60;
    int laser_min_pixel_count = 10, laser_close_radius = 1;
    float laser_min_elongation = 3.0f;
    float laser_smooth = 0.5f;
    std::vector<CrosshairColorProfileConfig> laser_colors;

    std::vector<HotkeyProfile> hotkeys;
    std::string active_hotkey_group;

    bool        macro_enabled = false;
    bool macro_programs_enabled = false;
    std::string macro_stop_key = "F12";
    std::vector<macros::Program> macro_programs;
    bool lua_enabled = false;
    std::string lua_stop_key = "F12", lua_script;
    std::vector<lua_scripts::ScriptEntry> lua_scripts;
    std::string lua_active_script;
    std::string macro_script_path;
    bool        macro_primary_button_events = false;

    bool loadConfig(const std::string& filename = "config.ini");
    bool saveConfig(const std::string& filename = "config.ini");

    void retargetConfigPath(const std::string& filename);

    std::string configPath() const { return config_path; }
    void setConfigPath(const std::string& path) { config_path = path; }

    void sync_class_filters_from_model(int class_count,
                                       const std::vector<std::string>& class_names);

    std::string joinStrings(const std::vector<std::string>& vec,
                            const std::string& delimiter = ",") const;

private:
    std::vector<std::string> splitString(const std::string& str, char delimiter = ',') const;
    std::string config_path;
    void writeDefaultsInPlace();
};

inline const CrosshairProfileConfig& crosshairProfileFor(const Config& cfg,int index) {
    if(index>=0 && index<static_cast<int>(cfg.hotkeys.size()) && cfg.hotkeys[index].crosshair_profile_configured)
        return cfg.hotkeys[index].crosshair;
    return static_cast<const CrosshairProfileConfig&>(cfg);
}

inline bool colorCrosshairActiveFor(const Config& cfg, int index) {
    if (index < 0 || index >= static_cast<int>(cfg.hotkeys.size()))
        return false;
    const auto& hk = cfg.hotkeys[static_cast<size_t>(index)];
    return hk.crosshair_detect_enabled ||
           (hk.class_crosshair_enabled && crosshairProfileFor(cfg, index).crosshair_class_color_enhance);
}

inline bool isProtectedCrosshairClass(const Config& cfg, int classId) {
    if (classId < 0) return false;
    for (int i = 0; i < static_cast<int>(cfg.hotkeys.size()); ++i) {
        const auto& hk = cfg.hotkeys[static_cast<size_t>(i)];
        if (!hk.class_crosshair_enabled) continue;
        if (crosshairProfileFor(cfg, i).crosshair_class_id == classId)
            return true;
    }
    return false;
}

inline float protectedCrosshairClassMinConf(const Config& cfg, int classId) {
    float best = 2.0f;
    if (classId < 0) return best;
    for (int i = 0; i < static_cast<int>(cfg.hotkeys.size()); ++i) {
        const auto& hk = cfg.hotkeys[static_cast<size_t>(i)];
        if (!hk.class_crosshair_enabled) continue;
        const auto& p = crosshairProfileFor(cfg, i);
        if (p.crosshair_class_id != classId) continue;
        const float conf = (std::isfinite(p.crosshair_class_min_conf) && p.crosshair_class_min_conf > 0.0)
            ? static_cast<float>(std::clamp(p.crosshair_class_min_conf, 0.0, 1.0))
            : cfg.confidence_threshold;
        best = std::min(best, conf);
    }
    return best;
}

#endif // CONFIG_H
