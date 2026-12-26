#pragma once
#include <array>
#include <string>
namespace mouse_driver {
// DHZ's wire protocol takes symbolic USB key names, never decimal HID usages.
inline const std::array<std::string,256>& dhzKeyNames(){
    static const auto names=[] {
        std::array<std::string,256> result;
        for(int i=0;i<26;++i)result[4+i]="KEY_"+std::string(1,char('A'+i));
        for(int i=1;i<=9;++i)result[29+i]="KEY_"+std::to_string(i);result[39]="KEY_0";
        for(int i=1;i<=12;++i)result[57+i]="KEY_F"+std::to_string(i);
        for(int i=13;i<=24;++i)result[104+i-13]="KEY_F"+std::to_string(i);
        const char* basic[]={"ENTER","ESC","BACKSPACE","TAB","SPACE","MINUS","EQUAL","LEFTBRACE","RIGHTBRACE","BACKSLASH","HASHTILDE","SEMICOLON","APOSTROPHE","GRAVE","COMMA","DOT","SLASH","CAPSLOCK"};
        for(int i=0;i<18;++i)result[40+i]="KEY_"+std::string(basic[i]);
        const char* extended[]={"SYSRQ","SCROLLLOCK","PAUSE","INSERT","HOME","PAGEUP","DELETE","END","PAGEDOWN","RIGHT","LEFT","DOWN","UP","NUMLOCK","KPSLASH","KPASTERISK","KPMINUS","KPPLUS","KPENTER","KP1","KP2","KP3","KP4","KP5","KP6","KP7","KP8","KP9","KP0","KPDOT","102ND","COMPOSE","POWER","KPEQUAL"};
        for(int i=0;i<34;++i)result[70+i]="KEY_"+std::string(extended[i]);
        const char* mods[]={"LCTRL","LSHIFT","LALT","LMETA","RCTRL","RSHIFT","RALT","RMETA"};
        for(int i=0;i<8;++i)result[224+i]="KEY_MOD_"+std::string(mods[i]);
        return result;
    }();return names;
}
inline std::string dhzKeyName(int hid){return hid>0&&hid<256?dhzKeyNames()[hid]:std::string{};}
}
