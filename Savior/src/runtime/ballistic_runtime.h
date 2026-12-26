#pragma once

#include "runtime/aimpoint_recoil.h"
#include "runtime/ballistic_playback.h"
#include <string_view>

namespace runtime::ballistics {
class LibraryPlayback {
public:
    void resetPlayback() {
        playback_.reset();
        playingHotkey_ = -1;
        playingPlan_.clear();
    }

    template<class Find>
    void updateConfiguration(const Config& old, const Config& next, Find find) {
        if (old.active_hotkey_group != next.active_hotkey_group) keys_.clear();
        slots_.resize(next.hotkeys.size());
        for (size_t i = 0; i < slots_.size(); ++i) {
            auto& slot = slots_[i];
            if (i >= old.hotkeys.size() || !sameHotkey(old.hotkeys[i], next.hotkeys[i])) {
                slot = {};
                if (playingHotkey_ == static_cast<int>(i)) resetPlayback();
                continue;
            }
            const auto& previous = old.hotkeys[i];
            const auto& current = next.hotkeys[i];
            const auto* previousLink = slot.selected.empty() ? nullptr : find(old, slot.selected);
            const auto* currentLink = slot.selected.empty() ? nullptr : find(next, slot.selected);
            const bool renumbered = previousLink && currentLink &&
                old.aimpoint_recoil_profiles.size() != next.aimpoint_recoil_profiles.size() &&
                (previousLink->name != currentLink->name || previousLink->steps != currentLink->steps);
            if (previous.ballistic_plan != current.ballistic_plan ||
                aimSourceOf(previous) != aimSourceOf(current) || renumbered ||
                (!slot.selected.empty() && (!currentLink || !binding(current, slot.selected).link.enabled))) {
                slot = {};
            }
        }
        if (playingHotkey_ < 0) return;
        const auto i = static_cast<size_t>(playingHotkey_);
        const auto* before = find(old, playingPlan_);
        const auto* after = find(next, playingPlan_);
        if (i >= next.hotkeys.size() || aimSourceOf(next.hotkeys[i]) != HotkeyAimSource::Ballistic ||
            !before || !after || before->steps != after->steps ||
            (before->name != after->name && old.aimpoint_recoil_profiles.size() != next.aimpoint_recoil_profiles.size()) ||
            trigger(old, binding(old.hotkeys[i], playingPlan_)) != trigger(next, binding(next.hotkeys[i], playingPlan_)))
            resetPlayback();
    }

    template<class Pressed, class Find>
    control::Counts advance(const Config& config, int hotkeyIndex, int64_t now,
                            Pressed pressed, Find find, bool outputReady,
                            bool aimTriggered = true) {
        slots_.resize(config.hotkeys.size());
        if (!initialized_ || configuredMaster_ != config.recoil_global_enabled ||
            configuredLinkage_ != config.recoil_link_enabled) {
            initialized_ = true;
            configuredMaster_ = master_ = config.recoil_global_enabled;
            configuredLinkage_ = config.recoil_link_enabled;
            std::fill(slots_.begin(), slots_.end(), Slot{});
            keys_.clear();
        }

        bool paused = false;
        if (config.recoil_link_enabled) {
            std::map<std::string, bool> down;
            auto held = [&](const std::string& key) {
                if (key.empty()) return false;
                auto [it, inserted] = down.try_emplace(key, false);
                if (inserted) it->second = pressed(key);
                return it->second;
            };
            auto edge = [&](const std::string& key) {
                const bool current = held(key);
                const auto last = keys_.find(key);
                return current && last != keys_.end() && !last->second;
            };
            if (edge(config.recoil_master_on)) {
                master_ = true;
                for (auto& slot : slots_) slot.suspended = false;
            }
            if (edge(config.recoil_master_off)) master_ = false;
            for (const auto& key : config.recoil_pause_keys) if (held(key)) paused = true;
            for (size_t i = 0; i < config.hotkeys.size(); ++i) {
                const auto& hotkey = config.hotkeys[i];
                if (hotkey.enabled && hotkey.group == config.active_hotkey_group &&
                    aimSourceOf(hotkey) == HotkeyAimSource::Ballistic)
                    updateLink(config, hotkey, slots_[i], edge, find, master_);
            }
            keys_ = std::move(down);
        }

        if (!master_ || paused || !outputReady || hotkeyIndex < 0 ||
            static_cast<size_t>(hotkeyIndex) >= config.hotkeys.size()) {
            resetPlayback();
            return {};
        }
        const auto& hotkey = config.hotkeys[hotkeyIndex];
        const auto& slot = slots_[hotkeyIndex];
        const auto& id = slot.selected.empty() ? hotkey.ballistic_plan : slot.selected;
        if (slot.suspended || id.empty() || !hotkey.enabled || aimSourceOf(hotkey) != HotkeyAimSource::Ballistic ||
            hotkey.group != config.active_hotkey_group ||
            !recoilHotkeyHeld(hotkey.keys, hotkey.keys_chord, pressed)) {
            resetPlayback();
            return {};
        }
        const auto* plan = find(config, id);
        const auto [keys, allKeys] = trigger(config, binding(hotkey, id));
        const auto inputs = recoilInputKeys(std::string(keys));
        if (!plan || (keys != "None" && (inputs.empty() ||
            !(allKeys ? std::all_of(inputs.begin(), inputs.end(), pressed)
                      : std::any_of(inputs.begin(), inputs.end(), pressed))))) {
            resetPlayback();
            return {};
        }
        if (config.recoil_require_aim_trigger && !aimTriggered) {
            resetPlayback();
            return {};
        }
        if (playingHotkey_ != hotkeyIndex || playingPlan_ != id) {
            playback_.reset();
            playingHotkey_ = hotkeyIndex;
            playingPlan_ = id;
        }
        const auto delta = playback_.advance(now, plan->steps);
        return {std::clamp(delta.x, -32767, 32767), std::clamp(delta.y, -32767, 32767)};
    }

private:
    struct Slot {
        std::string selected;
        bool suspended = false;
    };

    static bool sameHotkey(const HotkeyProfile& before, const HotkeyProfile& after) {
        return before.name == after.name && before.group == after.group &&
            before.keys == after.keys && before.keys_chord == after.keys_chord;
    }

    static const BallisticBinding& binding(const HotkeyProfile& hotkey, const std::string& id) {
        static const BallisticBinding defaults;
        const auto it = hotkey.ballistic_bindings.find(id);
        return it == hotkey.ballistic_bindings.end() ? defaults : it->second;
    }

    static std::pair<std::string_view, bool> trigger(const Config& cfg, const BallisticBinding& settings) {
        if (settings.trigger.empty()) return {cfg.recoil_global_input, cfg.recoil_global_all_keys};
        return {settings.trigger, settings.allKeys};
    }

    template<class Find>
    static bool validLink(const Config& config, const HotkeyProfile& hotkey, const std::string& id, Find find) {
        return binding(hotkey, id).link.enabled && find(config, id);
    }

    template<class Edge, class Find>
    static void updateLink(const Config& config, const HotkeyProfile& hotkey, Slot& slot,
                           Edge edge, Find find, bool master) {
        std::string on, toggle;
        bool off = false;
        for (const auto& [id, state] : hotkey.ballistic_bindings) {
            if (!validLink(config, hotkey, id, find)) continue;
            for (const auto& key : state.link.toggle)
                if (edge(key) && toggle.empty()) toggle = id;
            for (const auto& key : state.link.on)
                if (edge(key) && on.empty()) on = id;
            for (const auto& key : state.link.off)
                if (edge(key)) off = true;
        }
        if (!master) return;
        if (!toggle.empty()) {
            const auto& current = slot.selected.empty() ? hotkey.ballistic_plan : slot.selected;
            slot.suspended = toggle == current && !slot.suspended;
            slot.selected = std::move(toggle);
        } else if (!on.empty()) {
            slot.selected = std::move(on);
            slot.suspended = false;
        } else if (off) {
            slot.suspended = true;
        }
    }

    Playback playback_;
    int playingHotkey_ = -1;
    std::string playingPlan_;
    std::vector<Slot> slots_;
    std::map<std::string, bool> keys_;
    bool initialized_ = false, configuredMaster_ = false, configuredLinkage_ = false;
    bool master_ = false;
};
}
