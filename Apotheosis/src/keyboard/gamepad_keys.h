#pragma once
#include <array>
#include <string>
namespace gamepad_keys {
struct Entry { const char* id; const char* label; unsigned index; };
inline constexpr std::array<Entry,18> entries{{
    {"GamepadUp",u8"手柄 · 十字键上",0},{"GamepadDown",u8"手柄 · 十字键下",1},
    {"GamepadLeft",u8"手柄 · 十字键左",2},{"GamepadRight",u8"手柄 · 十字键右",3},
    {"GamepadStart",u8"手柄 · Start",4},{"GamepadBack",u8"手柄 · Back",5},
    {"GamepadLS",u8"手柄 · LS/L3 按下",6},{"GamepadRS",u8"手柄 · RS/R3 按下",7},
    {"GamepadLB",u8"手柄 · LB",8},{"GamepadRB",u8"手柄 · RB",9},
    {"GamepadGuide",u8"手柄 · Guide",10},{"GamepadA",u8"手柄 · A",12},
    {"GamepadB",u8"手柄 · B",13},{"GamepadX",u8"手柄 · X",14},
    {"GamepadY",u8"手柄 · Y",15},{"GamepadLT",u8"手柄 · LT",16},
    {"GamepadRT",u8"手柄 · RT",17},{"GamepadReserved",u8"手柄 · 保留键",11}
}};
inline int index(const std::string& id){for(const auto& e:entries)if(id==e.id)return static_cast<int>(e.index);return -1;}
}
