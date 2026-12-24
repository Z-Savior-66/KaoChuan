#pragma once
#include "config/config.h"
#include <set>
#include <tuple>
#include <utility>

// Five Box checks rising edges in toggle / on / off order. Pause keys are level-sensitive.
class RecoilWeaponLinkSampler {
    std::map<std::string,bool> previous_;
public:
    template<class Pressed> bool update(Config& cfg, Pressed pressed) {
        if (!cfg.recoil_link_enabled) {
            previous_.clear();
            return std::exchange(cfg.recoil_link_paused, false);
        }
        auto state = [&] { return std::tuple{cfg.recoil_link_master_active, cfg.recoil_link_armed,
            cfg.recoil_link_paused, cfg.aimpoint_recoil_active_profile}; };
        const auto before = state();
        std::map<std::string,bool> down;
        std::set<std::string> edges;
        auto read = [&](const std::string& key) {
            if (key.empty() || key=="None") return false;
            auto [entry, fresh] = down.try_emplace(key,false);
            if (fresh) {
                entry->second = pressed(key);
                const auto last = previous_.find(key);
                if (entry->second && last != previous_.end() && !last->second) edges.insert(key);
            }
            return entry->second;
        };
        read(cfg.recoil_master_on); read(cfg.recoil_master_off);
        cfg.recoil_link_paused = false;
        for (const auto& k : cfg.recoil_pause_keys) cfg.recoil_link_paused |= read(k);
        for (const auto& p : cfg.aimpoint_recoil_profiles) if (p.link.enabled)
            for (const auto* list : {&p.link.toggle,&p.link.on,&p.link.off})
                for (const auto& key : *list) read(key);
        previous_.swap(down);
        if (edges.count(cfg.recoil_master_on)) cfg.recoil_link_master_active = cfg.recoil_link_armed = true;
        if (edges.count(cfg.recoil_master_off)) cfg.recoil_link_master_active = cfg.recoil_link_armed = false;
        if (cfg.recoil_link_master_active && !edges.empty()) {
            for (auto action : {&RecoilWeaponLink::toggle, &RecoilWeaponLink::on, &RecoilWeaponLink::off}) {
                for (size_t i=0; i<cfg.aimpoint_recoil_profiles.size(); ++i) {
                    const auto& link = cfg.aimpoint_recoil_profiles[i].link;
                    const auto& keys = link.*action;
                    if (!link.enabled || !std::any_of(keys.begin(),keys.end(),[&](const auto& k){return edges.count(k)!=0;})) continue;
                    const int id = static_cast<int>(i)+1;
                    if (action == &RecoilWeaponLink::off) cfg.recoil_link_armed = false;
                    else {
                        cfg.recoil_link_armed = action == &RecoilWeaponLink::on ||
                            cfg.aimpoint_recoil_active_profile != id || !cfg.recoil_link_armed;
                        cfg.aimpoint_recoil_active_profile = id;
                    }
                    return before != state();
                }
            }
        }
        return before != state();
    }
};
