#pragma once
#include <algorithm>
#include <array>
#include <cctype>
#include <string>
#include <unordered_map>
namespace lua_scripts {
inline int logitechKey(std::string name){
    std::transform(name.begin(),name.end(),name.begin(),[](unsigned char c){return char(std::tolower(c));});
    if(name.size()==1){const char c=name[0];if(c>='a'&&c<='z')return c-'a'+4;if(c>='1'&&c<='9')return c-'1'+30;if(c=='0')return 39;}
    if(name.size()>=2&&name[0]=='f'){try{const int n=std::stoi(name.substr(1));if(name=="f"+std::to_string(n)&&n>=1&&n<=24)return n<=12?57+n:104+n-13;}catch(...) {}}
    static const std::unordered_map<std::string,int> keys={
        {"enter",40},{"return",40},{"escape",41},{"esc",41},{"backspace",42},{"tab",43},{"spacebar",44},{"space",44},
        {"minus",45},{"-",45},{"equal",46},{"=",46},{"lbracket",47},{"[",47},{"rbracket",48},{"]",48},{"backslash",49},{"\\",49},
        {"semicolon",51},{";",51},{"apostrophe",52},{"quote",52},{"'",52},{"tilde",53},{"grave",53},{"`",53},{"comma",54},{",",54},{"period",55},{".",55},{"slash",56},{"/",56},
        {"capslock",57},{"printscreen",70},{"scrolllock",71},{"pause",72},{"insert",73},{"home",74},{"pageup",75},{"delete",76},{"end",77},{"pagedown",78},
        {"right",79},{"left",80},{"down",81},{"up",82},{"numlock",83},{"numslash",84},{"numdivide",84},{"numstar",85},{"nummultiply",85},
        {"numminus",86},{"numplus",87},{"numenter",88},{"num1",89},{"num2",90},{"num3",91},{"num4",92},{"num5",93},{"num6",94},{"num7",95},{"num8",96},{"num9",97},{"num0",98},{"numperiod",99},{"numdecimal",99},{"nonusbackslash",100},{"apps",101},
        {"lctrl",224},{"lcontrol",224},{"ctrl",224},{"control",224},{"lshift",225},{"shift",225},{"lalt",226},{"alt",226},{"lgui",227},{"lwin",227},
        {"rctrl",228},{"rcontrol",228},{"rshift",229},{"ralt",230},{"rgui",231},{"rwin",231}};
    const auto it=keys.find(name);return it==keys.end()?0:it->second;
}
inline int logitechScanKey(int code){
    // Numeric Logitech keys are PC Set-1/DirectInput scan codes, not HID usages.
    static const auto table=[] {
        std::array<int,256> a{};
        const std::pair<int,int> mapping[]={{1,41},{2,30},{3,31},{4,32},{5,33},{6,34},{7,35},{8,36},{9,37},{10,38},{11,39},{12,45},{13,46},{14,42},{15,43},
            {16,20},{17,26},{18,8},{19,21},{20,23},{21,28},{22,24},{23,12},{24,18},{25,19},{26,47},{27,48},{28,40},{29,224},
            {30,4},{31,22},{32,7},{33,9},{34,10},{35,11},{36,13},{37,14},{38,15},{39,51},{40,52},{41,53},{42,225},{43,49},
            {44,29},{45,27},{46,6},{47,25},{48,5},{49,17},{50,16},{51,54},{52,55},{53,56},{54,229},{55,85},{56,226},{57,44},{58,57},
            {69,83},{70,71},{71,95},{72,96},{73,97},{74,86},{75,92},{76,93},{77,94},{78,87},{79,89},{80,90},{81,91},{82,98},{83,99},
            {86,100},{87,68},{88,69},{156,88},{157,228},{181,84},{183,70},{184,230},{197,72},{199,74},{200,82},{201,75},{203,80},{205,79},{207,77},{208,81},{209,78},{210,73},{211,76},{219,227},{220,231},{221,101}};
        for(const auto [scan,hid]:mapping)a[scan]=hid;for(int i=0;i<10;++i)a[59+i]=58+i;return a;
    }();return code>0&&code<256?table[code]:0;
}
inline int deviceMouseButton(int logitech){return logitech==2?3:logitech==3?2:logitech;}
}
