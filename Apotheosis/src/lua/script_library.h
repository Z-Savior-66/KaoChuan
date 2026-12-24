#pragma once
#include <algorithm>
#include <string>
#include <vector>

namespace lua_scripts {
struct ScriptEntry { std::string id, name, source; };
inline const ScriptEntry* selectedScript(const std::vector<ScriptEntry>& scripts,const std::string& id){
    const auto it=std::find_if(scripts.begin(),scripts.end(),[&](const auto& s){return s.id==id;});
    return it==scripts.end()?nullptr:&*it;
}
inline const std::string& selectedSource(const std::vector<ScriptEntry>& scripts,const std::string& id,const std::string& legacy){
    const auto* script=selectedScript(scripts,id);return script?script->source:legacy;
}
}
