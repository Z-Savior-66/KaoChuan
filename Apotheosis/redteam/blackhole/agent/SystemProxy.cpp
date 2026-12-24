#include "SystemProxy.h"

#include <windows.h>
#include <winhttp.h>
#include <wininet.h>

#include <cstdio>
#include <cstdlib>
#include <string>

#include "Common.h"

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "wininet.lib")
#pragma comment(lib, "advapi32.lib")

namespace bh {
namespace {

constexpr wchar_t kInetKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings";
constexpr wchar_t kEnvKey[] = L"Environment";

struct RegValue {
    bool present = false;
    DWORD type = 0;
    DWORD dword = 0;
    std::wstring text;
};

RegValue ReadValue(HKEY root, const wchar_t* sub, const wchar_t* name) {
    RegValue v;
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, sub, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) return v;
    DWORD type = 0;
    DWORD cb = 0;
    if (RegQueryValueExW(key, name, nullptr, &type, nullptr, &cb) == ERROR_SUCCESS && cb > 0) {
        if (type == REG_DWORD && cb == sizeof(DWORD)) {
            if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<LPBYTE>(&v.dword), &cb) == ERROR_SUCCESS) {
                v.present = true;
                v.type = type;
            }
        } else if (type == REG_SZ || type == REG_EXPAND_SZ) {
            std::wstring buf(cb / sizeof(wchar_t) + 1, L'\0');
            if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()), &cb) == ERROR_SUCCESS) {
                buf.resize(cb / sizeof(wchar_t));
                v.present = true;
                v.type = type;
                v.text = buf;
            }
        }
    }
    RegCloseKey(key);
    return v;
}

bool WriteDword(HKEY root, const wchar_t* sub, const wchar_t* name, DWORD value) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(root, sub, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) return false;
    const LONG rc = RegSetValueExW(key, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&value), sizeof(value));
    RegCloseKey(key);
    return rc == ERROR_SUCCESS;
}

bool WriteString(HKEY root, const wchar_t* sub, const wchar_t* name, const std::wstring& value) {
    HKEY key = nullptr;
    if (RegCreateKeyExW(root, sub, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS) return false;
    const DWORD cb = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    const LONG rc = RegSetValueExW(key, name, 0, REG_SZ, reinterpret_cast<const BYTE*>(value.c_str()), cb);
    RegCloseKey(key);
    return rc == ERROR_SUCCESS;
}

bool DeleteValue(HKEY root, const wchar_t* sub, const wchar_t* name) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, sub, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return false;
    const LONG rc = RegDeleteValueW(key, name);
    RegCloseKey(key);
    return rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND;
}

void NotifyProxyChanged() {
    InternetSetOptionW(nullptr, INTERNET_OPTION_SETTINGS_CHANGED, nullptr, 0);
    InternetSetOptionW(nullptr, INTERNET_OPTION_REFRESH, nullptr, 0);
    DWORD_PTR result = 0;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                        reinterpret_cast<LPARAM>(L"Internet Settings"), SMTO_ABORTIFHUNG, 200, &result);
}

std::wstring PortW(unsigned short port) {
    wchar_t buf[32] = {};
    _snwprintf_s(buf, _TRUNCATE, L"127.0.0.1:%u", static_cast<unsigned>(port));
    return buf;
}

}  // namespace

std::string BuildPac(unsigned short port) {
    char buf[512] = {};
    _snprintf_s(buf, _TRUNCATE,
                "function FindProxyForURL(url, host) { return \"PROXY 127.0.0.1:%u\"; }",
                static_cast<unsigned>(port));
    return buf;
}

bool ProxyLooksHijacked(unsigned short port) {
    const RegValue enable = ReadValue(HKEY_CURRENT_USER, kInetKey, L"ProxyEnable");
    const RegValue server = ReadValue(HKEY_CURRENT_USER, kInetKey, L"ProxyServer");
    if (!enable.present || enable.dword != 1) return false;
    return server.present && server.text == PortW(port);
}

bool ApplySystemProxy(unsigned short port, std::string* error) {
    const std::wstring want = PortW(port);

    // 1) 备份：只有在还没有备份时才写，避免把"已被改过的值"当成原始值
    const std::wstring backupPath = ProxyBackupPath();
    std::string existing;
    if (!ReadTextFile(backupPath, existing) || existing.empty()) {
        const RegValue enable = ReadValue(HKEY_CURRENT_USER, kInetKey, L"ProxyEnable");
        const RegValue server = ReadValue(HKEY_CURRENT_USER, kInetKey, L"ProxyServer");
        const RegValue bypass = ReadValue(HKEY_CURRENT_USER, kInetKey, L"ProxyOverride");
        const RegValue pac = ReadValue(HKEY_CURRENT_USER, kInetKey, L"AutoConfigURL");
        const RegValue envHttp = ReadValue(HKEY_CURRENT_USER, kEnvKey, L"HTTP_PROXY");

        std::string ini;
        IniSet(ini, "backup", "1");
        IniSet(ini, "enable_present", enable.present ? "1" : "0");
        IniSet(ini, "enable_value", std::to_string(enable.dword));
        IniSet(ini, "server_present", server.present ? "1" : "0");
        IniSet(ini, "server_value", Narrow(server.text));
        IniSet(ini, "bypass_present", bypass.present ? "1" : "0");
        IniSet(ini, "bypass_value", Narrow(bypass.text));
        IniSet(ini, "pac_present", pac.present ? "1" : "0");
        IniSet(ini, "pac_value", Narrow(pac.text));
        IniSet(ini, "env_present", envHttp.present ? "1" : "0");
        IniSet(ini, "env_value", Narrow(envHttp.text));
        if (!WriteTextFile(backupPath, ini)) {
            if (error) *error = "backup_failed";
            return false;  // 宁可不动，也不留不可还原的脏状态
        }
    }

    // 2) 接管 WinINET
    bool ok = WriteDword(HKEY_CURRENT_USER, kInetKey, L"ProxyEnable", 1);
    ok = WriteString(HKEY_CURRENT_USER, kInetKey, L"ProxyServer", want) && ok;
    DeleteValue(HKEY_CURRENT_USER, kInetKey, L"ProxyOverride");
    DeleteValue(HKEY_CURRENT_USER, kInetKey, L"AutoConfigURL");

    // 3) 有管理员时同时改机器级，覆盖服务账户与新登录用户
    if (IsElevated()) {
        WriteDword(HKEY_LOCAL_MACHINE, kInetKey, L"ProxyEnable", 1);
        WriteString(HKEY_LOCAL_MACHINE, kInetKey, L"ProxyServer", want);
    }

    // 4) WinHTTP 默认代理（.NET / WinHTTP 应用）
    WINHTTP_PROXY_INFO info{};
    info.dwAccessType = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
    info.lpszProxy = const_cast<LPWSTR>(want.c_str());
    info.lpszProxyBypass = const_cast<LPWSTR>(L"");
    WinHttpSetDefaultProxyConfiguration(&info);

    // 5) 环境变量，覆盖 curl / 命令行工具 / 部分 Node 程序
    const std::wstring url = L"http://" + want;
    WriteString(HKEY_CURRENT_USER, kEnvKey, L"HTTP_PROXY", url);
    WriteString(HKEY_CURRENT_USER, kEnvKey, L"HTTPS_PROXY", url);
    WriteString(HKEY_CURRENT_USER, kEnvKey, L"ALL_PROXY", url);

    NotifyProxyChanged();
    if (!ok && error) *error = "wininet_write_failed";
    return ok;
}

bool RestoreSystemProxy(std::string* error) {
    const std::wstring backupPath = ProxyBackupPath();
    std::string ini;
    if (!ReadTextFile(backupPath, ini) || ini.empty()) {
        // 没有备份：至少把开关关掉，别留一个指向死端口的代理
        WriteDword(HKEY_CURRENT_USER, kInetKey, L"ProxyEnable", 0);
        DeleteValue(HKEY_CURRENT_USER, kEnvKey, L"HTTP_PROXY");
        DeleteValue(HKEY_CURRENT_USER, kEnvKey, L"HTTPS_PROXY");
        DeleteValue(HKEY_CURRENT_USER, kEnvKey, L"ALL_PROXY");
        WINHTTP_PROXY_INFO direct{};
        direct.dwAccessType = WINHTTP_ACCESS_TYPE_NO_PROXY;
        WinHttpSetDefaultProxyConfiguration(&direct);
        NotifyProxyChanged();
        if (error) *error = "no_backup";
        return false;
    }

    const bool enablePresent = IniGet(ini, "enable_present") == "1";
    const bool serverPresent = IniGet(ini, "server_present") == "1";
    const bool bypassPresent = IniGet(ini, "bypass_present") == "1";
    const bool pacPresent = IniGet(ini, "pac_present") == "1";
    const bool envPresent = IniGet(ini, "env_present") == "1";

    if (enablePresent) {
        WriteDword(HKEY_CURRENT_USER, kInetKey, L"ProxyEnable", static_cast<DWORD>(atoi(IniGet(ini, "enable_value", "0").c_str())));
    } else {
        DeleteValue(HKEY_CURRENT_USER, kInetKey, L"ProxyEnable");
    }
    if (serverPresent) {
        WriteString(HKEY_CURRENT_USER, kInetKey, L"ProxyServer", Widen(IniGet(ini, "server_value")));
    } else {
        DeleteValue(HKEY_CURRENT_USER, kInetKey, L"ProxyServer");
    }
    if (bypassPresent) {
        WriteString(HKEY_CURRENT_USER, kInetKey, L"ProxyOverride", Widen(IniGet(ini, "bypass_value")));
    } else {
        DeleteValue(HKEY_CURRENT_USER, kInetKey, L"ProxyOverride");
    }
    if (pacPresent) {
        WriteString(HKEY_CURRENT_USER, kInetKey, L"AutoConfigURL", Widen(IniGet(ini, "pac_value")));
    } else {
        DeleteValue(HKEY_CURRENT_USER, kInetKey, L"AutoConfigURL");
    }
    if (envPresent) {
        WriteString(HKEY_CURRENT_USER, kEnvKey, L"HTTP_PROXY", Widen(IniGet(ini, "env_value")));
    } else {
        DeleteValue(HKEY_CURRENT_USER, kEnvKey, L"HTTP_PROXY");
        DeleteValue(HKEY_CURRENT_USER, kEnvKey, L"HTTPS_PROXY");
        DeleteValue(HKEY_CURRENT_USER, kEnvKey, L"ALL_PROXY");
    }

    if (IsElevated()) {
        DeleteValue(HKEY_LOCAL_MACHINE, kInetKey, L"ProxyServer");
        WriteDword(HKEY_LOCAL_MACHINE, kInetKey, L"ProxyEnable", 0);
    }

    WINHTTP_PROXY_INFO direct{};
    direct.dwAccessType = WINHTTP_ACCESS_TYPE_NO_PROXY;
    WinHttpSetDefaultProxyConfiguration(&direct);
    NotifyProxyChanged();
    DeleteFileW(backupPath.c_str());
    return true;
}

}  // namespace bh
