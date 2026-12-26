// 系统代理面接管与还原。接管前把原值写进 proxy.ini，写失败就不接管。
#pragma once

#include <string>

namespace bh {

struct ProxyState {
    bool ok = false;         // 是否已接管
    bool hadBackup = false;  // proxy.ini 是否存在
    unsigned short port = 0;
};

// 接管：HKCU（+ 有管理员时的 HKLM）Internet Settings、WinHTTP 默认代理、用户环境变量。
bool ApplySystemProxy(unsigned short port, std::string* error);
// 还原：按 proxy.ini 回写/删除；没有备份则清掉代理开关。
bool RestoreSystemProxy(std::string* error);
// 只做一次轻量复核（看当前值是不是还指着我们的端口）。
bool ProxyLooksHijacked(unsigned short port);

// 生成 PAC 正文（不带 DIRECT 兜底才是真黑洞）。
std::string BuildPac(unsigned short port);

}  // namespace bh
