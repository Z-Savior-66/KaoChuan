// 持久化阶梯：计划任务（logon + boot + 失败重启）→ Run 键 → 服务。
#pragma once

#include <string>

namespace bh {

struct PersistOptions {
    std::wstring exe;
    std::wstring args;       // "--daemon"
    std::wstring guardArgs;  // "--ensure"
    std::wstring serviceArgs = L"--service";  // 服务模式入口
    bool task = true;
    bool runKey = true;
    bool service = false;
    bool asSystem = false;
};

bool InstallPersistence(const PersistOptions& o, std::string* error);
bool RemovePersistence();
bool TasksPresent();
bool RunKeyPresent();
bool ServicePresent();

}  // namespace bh
