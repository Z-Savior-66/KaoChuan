#pragma once
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <string>

namespace AutoCapture {
inline std::string profileFolderName(const std::string& profile){
    std::string name;
    // Paths in configuration are UTF-8; keep non-ASCII bytes intact.
    const auto encoded=std::filesystem::u8path(profile).stem().u8string();
    name.assign(encoded.begin(),encoded.end());
    for(char& c:name)if(static_cast<unsigned char>(c)<32||std::string("<>:\"/\\|?*").find(c)!=std::string::npos)c='_';
    while(!name.empty()&&(name.back()=='.'||name.back()==' '))name.pop_back();
    if(name.empty()||name=="."||name=="..")name="default";
    std::string upper=name.substr(0,name.find('.'));for(char& c:upper)c=static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    if(upper=="CON"||upper=="PRN"||upper=="AUX"||upper=="NUL"||
       (upper.size()==4&&(upper.starts_with("COM")||upper.starts_with("LPT"))&&upper[3]>='1'&&upper[3]<='9'))name="_"+name;
    return name;
}
inline std::string captureDateFolder(std::time_t at) {
    std::tm local{};
#ifdef _WIN32
    if (localtime_s(&local, &at) != 0) return "unknown-date";
#else
    if (!localtime_r(&at, &local)) return "unknown-date";
#endif
    char date[16];
    std::snprintf(date, sizeof(date), "%04d-%02d-%02d", local.tm_year + 1900, local.tm_mon + 1, local.tm_mday);
    return date;
}
inline std::filesystem::path captureDirectory(const std::string& base,const std::string& profile,bool separate,
                                             bool byDate=false,std::time_t at=std::time(nullptr)){
    auto path=std::filesystem::u8path(base.empty()?"screenshots/auto":base);
    if (separate) path /= std::filesystem::u8path(profileFolderName(profile));
    if (byDate) path /= captureDateFolder(at);
    return path;
}
}
