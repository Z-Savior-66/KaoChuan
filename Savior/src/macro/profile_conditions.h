#pragma once
#include "rule_logic.h"
#include "config/config.h"
#include <filesystem>
namespace macros {
inline void appendProfileConditions(RuleSnapshot& snapshot,const Config& cfg,int activeHotkey){
    snapshot.values["profile.name"]=Value::string(std::filesystem::path(cfg.configPath()).stem().u8string());
    for(int i=0;i<int(cfg.hotkeys.size());++i){const auto& h=cfg.hotkeys[i];const auto name=h.group+"/"+h.name;
        snapshot.values["hotkey.enabled:"+name]=Value::numeric(h.enabled);
        snapshot.values["hotkey.active:"+name]=Value::numeric(i==activeHotkey&&h.enabled&&h.group==cfg.active_hotkey_group);
    }
}
}
