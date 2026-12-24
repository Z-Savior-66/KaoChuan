#pragma once
#include <array>
#include <charconv>
#include <string>
#include <string_view>
#include <vector>

namespace mouse_driver::ferrum_protocol {
// Software API callback: Keys(4, 225)\r\n>>> . It is a complete snapshot,
// including Keys() on release, and can follow the serial console prompt.
// https://docs.xferrum.dev/software_api/km_api/keyboard/keys/key_state_change_callback.html
inline bool keyboardReport(std::string_view line, std::array<bool,256>& result) {
    const auto start=line.find("Keys(");
    if(start==std::string_view::npos)return false;
    const auto end=line.find(')',start+5);
    if(end==std::string_view::npos)return false;
    auto list=line.substr(start+5,end-start-5);
    auto trim=[](std::string_view text) {
        const auto first=text.find_first_not_of(" \t\r\n");
        if(first==std::string_view::npos)return std::string_view{};
        return text.substr(first,text.find_last_not_of(" \t\r\n")-first+1);
    };
    std::array<bool,256> keys{};
    list=trim(list);
    while(!list.empty()) {
        const auto comma=list.find(',');
        const auto token=trim(list.substr(0,comma));
        if(token.empty())return false;
        int hid=0;
        const auto parsed=std::from_chars(token.data(),token.data()+token.size(),hid);
        if(parsed.ec!=std::errc{} || parsed.ptr!=token.data()+token.size() ||
           hid<=0 || hid>=256)return false;
        keys[hid]=true;
        if(comma==std::string_view::npos)break;
        list=trim(list.substr(comma+1));
        if(list.empty())return false;
    }
    result=keys;
    return true;
}

// Software API: one report for a chord, without firmware-randomized press()
// durations. https://docs.xferrum.dev/software_api/km_api/keyboard/keys/multi.html
inline std::vector<int> chordKeys(int hid, int modifiers) {
    if (hid <= 0 || hid >= 256 || modifiers < 0 || modifiers > 255) return {};
    std::vector<int> keys;
    for (int i=0;i<8;++i) if ((modifiers & (1<<i)) && hid!=224+i) keys.push_back(224+i);
    keys.push_back(hid);
    return keys;
}
inline std::string keyCommand(const std::vector<int>& keys, bool down) {
    if (keys.empty()) return {};
    for (int key:keys) if (key<=0 || key>=256) return {};
    std::string result=keys.size()==1 ? (down?"km.down(":"km.up(")
                                      : (down?"km.multidown(":"km.multiup(");
    for (size_t i=0;i<keys.size();++i) {
        if (i) result+=',';
        result+=std::to_string(keys[i]);
    }
    return result+')';
}
}
