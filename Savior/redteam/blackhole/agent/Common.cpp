#include "Common.h"

#include <bcrypt.h>
#include <dpapi.h>
#include <intrin.h>
#include <shlobj.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <vector>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "crypt32.lib")

namespace bh {
namespace {

std::atomic<bool> g_verbose{false};

std::string ToHex(const unsigned char* p, size_t n) {
    static const char* k = "0123456789abcdef";
    std::string out;
    out.resize(n * 2);
    for (size_t i = 0; i < n; ++i) {
        out[i * 2]     = k[p[i] >> 4];
        out[i * 2 + 1] = k[p[i] & 0xF];
    }
    return out;
}

std::string Hash(bool hmac, const std::string& key, const std::string& data) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(
            &alg, BCRYPT_SHA256_ALGORITHM, nullptr,
            hmac ? BCRYPT_ALG_HANDLE_HMAC_FLAG : 0))) {
        return {};
    }
    BCRYPT_HASH_HANDLE h = nullptr;
    NTSTATUS st = BCryptCreateHash(alg, &h, nullptr, 0,
                                   hmac ? reinterpret_cast<PUCHAR>(const_cast<char*>(key.data())) : nullptr,
                                   static_cast<ULONG>(hmac ? key.size() : 0), 0);
    if (!BCRYPT_SUCCESS(st)) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return {};
    }
    unsigned char digest[32] = {};
    st = BCryptHashData(h, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),
                        static_cast<ULONG>(data.size()), 0);
    if (BCRYPT_SUCCESS(st)) {
        st = BCryptFinishHash(h, digest, sizeof(digest), 0);
    }
    BCryptDestroyHash(h);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (!BCRYPT_SUCCESS(st)) {
        return {};
    }
    return ToHex(digest, sizeof(digest));
}

std::string ReadRegistryString(HKEY root, const wchar_t* sub, const wchar_t* value) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(root, sub, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return {};
    }
    wchar_t buf[512] = {};
    DWORD cb = sizeof(buf) - sizeof(wchar_t);
    DWORD type = 0;
    std::string out;
    if (RegQueryValueExW(key, value, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &cb) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ)) {
        buf[cb / sizeof(wchar_t)] = L'\0';
        out = Narrow(buf);
    }
    RegCloseKey(key);
    return out;
}

}  // namespace

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring ExePath() {
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD n = GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
    return std::wstring(buf, n);
}

std::wstring g_homeOverride;

void SetHomeOverride(const std::wstring& dir) { g_homeOverride = dir; }

std::wstring ProgramDataDir() {
    if (!g_homeOverride.empty()) { EnsureDir(g_homeOverride); return g_homeOverride; }
    wchar_t* base = nullptr;
    std::wstring dir;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramData, 0, nullptr, &base)) && base) {
        dir = base;
        CoTaskMemFree(base);
    } else {
        wchar_t buf[MAX_PATH] = {};
        GetEnvironmentVariableW(L"ProgramData", buf, static_cast<DWORD>(std::size(buf)));
        dir = buf;
    }
    if (!dir.empty() && dir.back() != L'\\') dir.push_back(L'\\');
    dir += kAgentDir;
    EnsureDir(dir);
    return dir;
}

std::wstring ConfigPath()     { return ProgramDataDir() + L"\\agent.ini"; }
std::wstring ProxyBackupPath(){ return ProgramDataDir() + L"\\proxy.ini"; }

bool EnsureDir(const std::wstring& dir) {
    if (CreateDirectoryW(dir.c_str(), nullptr)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}

bool IsElevated() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    TOKEN_ELEVATION elev{};
    DWORD cb = sizeof(elev);
    bool ok = GetTokenInformation(token, TokenElevation, &elev, cb, &cb) && elev.TokenIsElevated != 0;
    CloseHandle(token);
    return ok;
}

void Log(const std::string& line) {
    // 默认不落盘：日志本身就是运行时痕迹。--verbose 才开。
    if (!Verbose()) return;
    std::wstring path = ProgramDataDir() + L"\\agent.log";
    // 硬上限 512 KB：长跑不留下越来越大的时间线。
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad) &&
        (static_cast<unsigned long long>(fad.nFileSizeHigh) << 32 | fad.nFileSizeLow) > (512ull << 10)) {
        DeleteFileW(path.c_str());
    }
    SYSTEMTIME st{};
    GetLocalTime(&st);
    char stamp[40] = {};
    wsprintfA(stamp, "%04u-%02u-%02u %02u:%02u:%02u ", st.wYear, st.wMonth, st.wDay,
              st.wHour, st.wMinute, st.wSecond);
    std::string body = std::string(stamp) + line + "\r\n";
    HANDLE f = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(f, body.data(), static_cast<DWORD>(body.size()), &written, nullptr);
    CloseHandle(f);
}

void SetVerbose(bool on) { g_verbose = on; }
bool Verbose() { return g_verbose.load(std::memory_order_relaxed); }

const AgentNames& Names() {
    // 名称按机器派生：二进制里不留固定任务名/键名/服务名/进程名，
    // 同一台机器恒定（重启、重装后仍能找回自己的持久化项），换机即变。
    // 注意：scripts\purge.ps1 不能按固定名清理，改为按动作路径枚举（已同步修改）。
    static const AgentNames names = [] {
        const std::string hwid = CollectHwid();
        const std::string tag = hwid.substr(0, 8);
        const std::wstring wtag = Widen(tag);
        AgentNames n;
        n.task      = L"WSearch" + wtag;
        n.guardTask = L"WSearch" + wtag + L"m";
        n.runKey    = L"WSearch" + wtag;
        n.service   = L"WSearch" + wtag;
        // Local\ 而不是 Global\：Global 需要额外权限，本身就是一个强特征。
        n.mutex     = L"Local\\WSearch" + wtag;
        n.exe       = L"WSearch" + wtag + L".exe";
        return n;
    }();
    return names;
}

std::wstring InstalledExePath() {
    return ProgramDataDir() + L"\\" + Names().exe;
}

bool ProtectBlob(const std::string& plain, std::string* out) {
    DATA_BLOB in{};
    in.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(plain.data()));
    in.cbData = static_cast<DWORD>(plain.size());
    DATA_BLOB sealed{};
    // CRYPTPROTECT_LOCAL_MACHINE 只在提权时可用；普通用户态用当前用户密钥即可。
    if (!CryptProtectData(&in, L"cfg", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &sealed)) {
        return false;
    }
    out->assign(reinterpret_cast<const char*>(sealed.pbData), sealed.cbData);
    LocalFree(sealed.pbData);
    return true;
}

bool UnprotectBlob(const std::string& sealedIn, std::string* out) {
    if (sealedIn.empty()) return false;
    DATA_BLOB in{};
    in.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(sealedIn.data()));
    in.cbData = static_cast<DWORD>(sealedIn.size());
    DATA_BLOB plain{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &plain)) {
        return false;
    }
    out->assign(reinterpret_cast<const char*>(plain.pbData), plain.cbData);
    LocalFree(plain.pbData);
    return true;
}

std::string Sha256Hex(const std::string& data)      { return Hash(false, {}, data); }std::string HmacSha256Hex(const std::string& k, const std::string& d) { return Hash(true, k, d); }

std::string RandomHex(size_t bytes) {
    std::vector<unsigned char> buf(bytes);
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, buf.data(), static_cast<ULONG>(buf.size()),
                                        BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        for (size_t i = 0; i < bytes; ++i) buf[i] = static_cast<unsigned char>(rand() & 0xFF);
    }
    return ToHex(buf.data(), buf.size());
}

std::string CollectHwid() {
    std::string material;
    material += ReadRegistryString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", L"MachineGuid");
    material += '|';
    int regs[4] = {};
    __cpuid(regs, 0);
    char vendor[13] = {};
    memcpy(vendor, &regs[1], 4);
    memcpy(vendor + 4, &regs[3], 4);
    memcpy(vendor + 8, &regs[2], 4);
    material += vendor;
    material += '|';
    __cpuid(regs, 1);
    char pid[9] = {};
    wsprintfA(pid, "%08X", static_cast<unsigned>(regs[0]));
    material += pid;
    material += '|';
    wchar_t sysRoot[MAX_PATH] = {};
    GetWindowsDirectoryW(sysRoot, static_cast<UINT>(std::size(sysRoot)));
    DWORD serial = 0;
    GetVolumeInformationW(sysRoot, nullptr, 0, &serial, nullptr, nullptr, nullptr, 0);
    char vol[16] = {};
    wsprintfA(vol, "%08X", static_cast<unsigned>(serial));
    material += vol;
    return Sha256Hex(material);
}

bool ReadTextFile(const std::wstring& path, std::string& out) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    GetFileSizeEx(f, &size);
    if (size.QuadPart > 0 && size.QuadPart < (1 << 20)) {
        out.assign(static_cast<size_t>(size.QuadPart), '\0');
        DWORD read = 0;
        ReadFile(f, out.data(), static_cast<DWORD>(out.size()), &read, nullptr);
        out.resize(read);
    }
    CloseHandle(f);
    return true;
}

bool WriteTextFile(const std::wstring& path, const std::string& body) {
    EnsureDir(ProgramDataDir());
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(f, body.data(), static_cast<DWORD>(body.size()), &written, nullptr) != FALSE;
    CloseHandle(f);
    return ok;
}

std::string IniGet(const std::string& ini, const std::string& key, const std::string& fallback) {
    std::string needle = key + "=";
    size_t pos = 0;
    while (pos < ini.size()) {
        size_t end = ini.find('\n', pos);
        if (end == std::string::npos) end = ini.size();
        std::string line = ini.substr(pos, end - pos);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        size_t lead = line.find_first_not_of(" \t");
        if (lead != std::string::npos) line.erase(0, lead);
        if (line.rfind(needle, 0) == 0) return line.substr(needle.size());
        pos = end + 1;
    }
    return fallback;
}

void IniSet(std::string& ini, const std::string& key, const std::string& value) {
	std::string needle = key + "=";
	std::string entry  = key + "=" + value + "\r\n";
	size_t pos = 0;
	while (pos < ini.size()) {
		size_t end = ini.find('\n', pos);
		if (end == std::string::npos) end = ini.size();
		std::string line = ini.substr(pos, end - pos);
		size_t lead = line.find_first_not_of(" \t\r");
		if (lead != std::string::npos && line.compare(lead, needle.size(), needle) == 0) {
			ini.replace(pos, end - pos + 1, entry);
			return;
		}
		pos = end + 1;
	}
	ini += entry;
}

std::string ShortId(const std::string& s) {
	return s.size() <= 12 ? s : s.substr(0, 12);
}

}  // namespace bh
