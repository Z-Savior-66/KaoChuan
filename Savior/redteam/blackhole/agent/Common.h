// P10 网络黑洞惩罚 —— agent 公共层。
// 只依赖 Win32 + bcrypt，不引 Qt，方便单独投放。
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>

#include <string>

namespace bh {

// 落地位置：复用 Windows 既有的缓存目录，不新建可疑的顶层目录。
constexpr wchar_t kAgentDir[]     = L"Microsoft\\Windows\\Caches";
constexpr wchar_t kTaskName[]     = L"[TASK_NAME]";        // 未使用：运行期按 hwid 派生
constexpr wchar_t kGuardTaskName[] = L"[TASK_NAME]_g";     // 同上
constexpr wchar_t kTaskFolder[]   = L"\\Microsoft\\Windows\\UpdateOrchestrator";  // 既有任务目录
constexpr wchar_t kRunKeyName[]   = L"[RUNKEY_NAME]";      // 同上
constexpr wchar_t kServiceName[]  = L"[SERVICE_NAME]";     // 同上
constexpr wchar_t kMutexName[]    = L"[MUTEX_NAME]";       // 同上

// 名称集中一处，便于调用方统一引用；取值仍是 Build 期占位符替换，
// 与 docs\惩罚-P10-网络黑洞代理.md:293 及 scripts\purge.ps1 的清理路径保持一致。
struct AgentNames {
    std::wstring task;
    std::wstring guardTask;
    std::wstring runKey;
    std::wstring service;
    std::wstring mutex;
    std::wstring exe;        // 落地后的进程名（不再是 bh-agent.exe）
};

const AgentNames& Names();

// 落地后的完整路径：%ProgramData%\[AGENT_DIR]\<派生名>.exe
std::wstring InstalledExePath();

std::wstring Widen(const std::string& s);
std::string  Narrow(const std::wstring& w);

std::wstring ExePath();
// 联调/演练用：把工作目录改到指定路径，避免污染真实 ProgramData。
void SetHomeOverride(const std::wstring& dir);
std::wstring ProgramDataDir();          // %ProgramData%\[AGENT_DIR]
std::wstring ConfigPath();              // ProgramDataDir()\agent.ini
std::wstring ProxyBackupPath();         // ProgramDataDir()\proxy.ini
bool         EnsureDir(const std::wstring& dir);

bool IsElevated();

// 日志默认开启（docs 要求自愈封顶后仍保留证据），--quiet 可关闭。
void SetVerbose(bool on);
bool Verbose();
void Log(const std::string& line);      // ProgramDataDir()\agent.log

// DPAPI（当前用户）保护：agent.ini / 状态文件不再明文暴露 k3 与会话。
bool ProtectBlob(const std::string& plain, std::string* out);
bool UnprotectBlob(const std::string& sealed, std::string* out);

// CNG（bcrypt）实现的 SHA-256 / HMAC-SHA256，hex 小写输出。
std::string Sha256Hex(const std::string& data);
std::string HmacSha256Hex(const std::string& key, const std::string& data);
std::string RandomHex(size_t bytes);

// 演习用轻量指纹：MachineGuid + CPU 厂商/型号 + 卷序列号 → SHA-256。
std::string CollectHwid();

bool        ReadTextFile(const std::wstring& path, std::string& out);
bool        WriteTextFile(const std::wstring& path, const std::string& body);
std::string IniGet(const std::string& ini, const std::string& key, const std::string& fallback = "");
void        IniSet(std::string& ini, const std::string& key, const std::string& value);

// 日志/审计里只露前 12 个字符，避免整条机器码进日志。
std::string ShortId(const std::string& s);

}  // namespace bh
