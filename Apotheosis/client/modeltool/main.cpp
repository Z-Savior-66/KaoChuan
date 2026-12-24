// Apotheosis 模型加密授权器（图形界面版，单 exe）
//
//  ① 选模型文件 → 本地 AES-256-GCM 分块加密成 .apom（我们不保存任何模型文件）
//  ② 填服务器与 vendor 身份 → 把「模型 + 密钥 + 授权账号」登记到服务端
//  ③ 已有模型追加授权
//
// 容器格式与服务端/客户端一致：
//   "APOM" ver=3 chunk(LE32) base(8B) idLen(LE16) id，随后 [len(LE32)][nonce(12)|ct|tag]
//   每块 AAD = model_id|块序号
#include <windows.h>
#ifdef BH_WITH_VMP
#include "VMProtectSDK.h"
#pragma comment(lib, "VMProtectSDK64.lib")
#define VMP_BEGIN(k, n) VMProtectBegin##k(n)
#define VMP_END() VMProtectEnd()
#else
#define VMP_BEGIN(k, n) ((void)0)
#define VMP_END() ((void)0)
#endif
#include <windowsx.h>
#include <objidl.h>
#include <shlobj.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <gdiplus.h>
#include <bcrypt.h>
#include <winhttp.h>
#include "../../../shared/pinnedtls/pinned_http.h"
#include <wincrypt.h>

#include <cstdio>


#include <cstring>
#include <algorithm>
#include <cwctype>
#include <string>
#include <vector>
#include "settings_store.h"

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")

using namespace Gdiplus;

// ---------------------------------------------------------------- constants --

constexpr int kWidth = 900;
constexpr int kHeight = 680;
constexpr int kChunk = 1 << 20;
// 服务器地址不进界面、不进配置，直接编进 exe
#ifndef APOTH_PIN
#define APOTH_PIN ""
#endif
#ifndef APOTH_SERVER
#define APOTH_SERVER "https://43.142.96.150:8443"
#endif
const char* kServerUrl = APOTH_SERVER;

constexpr wchar_t kTitle[] = L"Apotheosis 模型加密授权器";

// ---------------------------------------------------------------- helpers ----

static std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}
static std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
static std::string HexOf(const unsigned char* p, size_t n) {
    static const char* k = "0123456789abcdef";
    std::string out(n * 2, '0');
    for (size_t i = 0; i < n; ++i) { out[i * 2] = k[p[i] >> 4]; out[i * 2 + 1] = k[p[i] & 0xF]; }
    return out;
}
static std::string GetText(HWND h) {
    int len = GetWindowTextLengthW(h);
    std::wstring s((size_t)len + 1, L'\0');
    GetWindowTextW(h, s.data(), len + 1);
    s.resize((size_t)len);
    return Narrow(s);
}
static void SetText(HWND h, const std::wstring& s) { SetWindowTextW(h, s.c_str()); }

// ------------------------------------------------------------------ crypto --

static bool Sha256(const std::vector<unsigned char>& data, std::string* hexOut) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) return false;
    unsigned char digest[32] = {};
    const bool ok = BCRYPT_SUCCESS(BCryptHash(alg, nullptr, 0, const_cast<PUCHAR>(data.data()),
                                              (ULONG)data.size(), digest, sizeof(digest)));
    BCryptCloseAlgorithmProvider(alg, 0);
    if (ok) *hexOut = HexOf(digest, sizeof(digest));
    return ok;
}

static std::string Sha256HexOf(const std::string& data) {
    std::string hex;
    if (!Sha256(std::vector<unsigned char>(data.begin(), data.end()), &hex)) return {};
    return hex;
}

static bool Sha256File(const std::wstring& path, std::string* hexOut, long long* sizeOut) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    BCRYPT_ALG_HANDLE alg = nullptr; BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) &&
              BCRYPT_SUCCESS(BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0));
    std::vector<unsigned char> buf(1 << 20); long long total = 0;
    while (ok) {
        DWORD got = 0;
        if (!ReadFile(f, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr)) { ok = false; break; }
        if (!got) break;
        total += got;
        ok = BCRYPT_SUCCESS(BCryptHashData(hash, buf.data(), got, 0));
    }
    unsigned char digest[32] = {};
    if (ok) ok = BCRYPT_SUCCESS(BCryptFinishHash(hash, digest, sizeof(digest), 0));
    if (hash) BCryptDestroyHash(hash); if (alg) BCryptCloseAlgorithmProvider(alg, 0); CloseHandle(f);
    if (ok) { *hexOut = HexOf(digest, sizeof(digest)); *sizeOut = total; }
    return ok;
}

static std::string JsonEscape(const std::string& input) {
    static const char hex[] = "0123456789abcdef";
    std::string out;
    for (unsigned char c : input) {
        if (c == '"' || c == '\\') { out.push_back('\\'); out.push_back(c); }
        else if (c < 0x20) { out += "\\u00"; out.push_back(hex[c >> 4]); out.push_back(hex[c & 15]); }
        else out.push_back(c);
    }
    return out;
}

static bool ValidModelID(const std::string& id) {
    if (id.empty() || id.size() > 128) return false;
    for (unsigned char c : id) if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.')) return false;
    return true;
}

static bool AesGcmSeal(const std::vector<unsigned char>& key, const std::vector<unsigned char>& nonce,
                       const std::vector<unsigned char>& plain, const std::string& aad,
                       std::vector<unsigned char>* out) {
    VMP_BEGIN(Virtualization, "gcm_seal");
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0))) return false;
    const wchar_t* mode = BCRYPT_CHAIN_MODE_GCM;
    BCRYPT_KEY_HANDLE hkey = nullptr;
    bool ok = BCRYPT_SUCCESS(BCryptSetProperty(alg, BCRYPT_CHAINING_MODE,
                                               reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(mode)),
                                               sizeof(BCRYPT_CHAIN_MODE_GCM), 0)) &&
              BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(
                  alg, &hkey, nullptr, 0, const_cast<PUCHAR>(key.data()), (ULONG)key.size(), 0));
    if (ok) {
        std::vector<unsigned char> buf(plain.size() + 16);
        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
        BCRYPT_INIT_AUTH_MODE_INFO(info);
        info.pbNonce = const_cast<PUCHAR>(nonce.data());
        info.cbNonce = (ULONG)nonce.size();
        info.pbAuthData = aad.empty() ? nullptr : reinterpret_cast<PUCHAR>(const_cast<char*>(aad.data()));
        info.cbAuthData = (ULONG)aad.size();
        info.pbTag = buf.data() + plain.size();
        info.cbTag = 16;
        ULONG done = 0;
        ok = BCRYPT_SUCCESS(BCryptEncrypt(hkey, const_cast<PUCHAR>(plain.data()), (ULONG)plain.size(), &info,
                                          nullptr, 0, buf.data(), (ULONG)buf.size(), &done, 0));
        if (ok) {
            buf.resize(plain.size() + 16);
            // 记录 = nonce(12) + ciphertext + tag，tag 已在尾部
            out->clear();
            out->insert(out->end(), nonce.begin(), nonce.end());
            out->insert(out->end(), buf.begin(), buf.end());
        }
    }
    if (hkey) BCryptDestroyKey(hkey);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
    VMP_END();
}

// -------------------------------------------------------------- encryption --

// 返回 false 时 err 带原因。成功时返回 sha256 / size / keyHex。
static bool EncryptModel(const std::wstring& srcPath, const std::wstring& dstPath, const std::string& modelId,
                         std::string* keyHex, std::string* shaHex, long long* outSize, std::string* err) {
    VMP_BEGIN(Ultra, "encrypt_model");
    std::vector<unsigned char> key(32);
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, key.data(), (ULONG)key.size(),
                                        BCRYPT_USE_SYSTEM_PREFERRED_RNG))) {
        *err = "key generation failed";
        return false;
    }

    HANDLE in = CreateFileW(srcPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL, nullptr);
    if (in == INVALID_HANDLE_VALUE) { *err = "cannot open model file"; return false; }
    HANDLE out = CreateFileW(dstPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) { CloseHandle(in); *err = "cannot write output file"; return false; }

    unsigned char base[8] = {};
    BCRYPT_ALG_HANDLE rng = nullptr;
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, base, 8, BCRYPT_USE_SYSTEM_PREFERRED_RNG))) { CloseHandle(in); CloseHandle(out); DeleteFileW(dstPath.c_str()); *err = "nonce generation failed"; return false; }
    (void)rng;

    std::vector<unsigned char> header;
    header.insert(header.end(), {'A', 'P', 'O', 'M', 3});
    unsigned char tmp4[4];
    tmp4[0] = (unsigned char)(kChunk & 0xFF); tmp4[1] = (unsigned char)((kChunk >> 8) & 0xFF);
    tmp4[2] = (unsigned char)((kChunk >> 16) & 0xFF); tmp4[3] = (unsigned char)((kChunk >> 24) & 0xFF);
    header.insert(header.end(), tmp4, tmp4 + 4);
    header.insert(header.end(), base, base + 8);
    const unsigned short idLen = (unsigned short)modelId.size();
    tmp4[0] = (unsigned char)(idLen & 0xFF); tmp4[1] = (unsigned char)((idLen >> 8) & 0xFF);
    header.insert(header.end(), tmp4, tmp4 + 2);
    header.insert(header.end(), modelId.begin(), modelId.end());

    DWORD written = 0;
    bool ok = WriteFile(out, header.data(), (DWORD)header.size(), &written, nullptr) && written == header.size();
    std::vector<unsigned char> chunk(kChunk);
    unsigned int index = 0;
    long long total = 0;
    while (ok) {
        DWORD got = 0;
        if (!ReadFile(in, chunk.data(), (DWORD)chunk.size(), &got, nullptr)) { ok = false; break; }
        if (got == 0) break;
        std::vector<unsigned char> plain(chunk.begin(), chunk.begin() + got);
        std::vector<unsigned char> nonce(12, 0);
        memcpy(nonce.data(), base, 8);
        nonce[8] = (unsigned char)(index & 0xFF);
        nonce[9] = (unsigned char)((index >> 8) & 0xFF);
        nonce[10] = (unsigned char)((index >> 16) & 0xFF);
        nonce[11] = (unsigned char)((index >> 24) & 0xFF);
        std::vector<unsigned char> record;
        const std::string aad = modelId + "|" + std::to_string(index);
        if (!AesGcmSeal(key, nonce, plain, aad, &record)) { ok = false; break; }
        unsigned char lenBuf[4] = {(unsigned char)(record.size() & 0xFF), (unsigned char)((record.size() >> 8) & 0xFF),
                                   (unsigned char)((record.size() >> 16) & 0xFF), (unsigned char)((record.size() >> 24) & 0xFF)};
        ok = WriteFile(out, lenBuf, 4, &written, nullptr) && written == 4 &&
             WriteFile(out, record.data(), (DWORD)record.size(), &written, nullptr) && written == record.size();
        total += (long long)got;
        ++index;
    }
    CloseHandle(in);
    CloseHandle(out);
    if (!ok || index == 0) { *err = "encryption failed or model is empty"; DeleteFileW(dstPath.c_str()); return false; }

    // 计算密文 sha256
    if (!Sha256File(dstPath, shaHex, outSize)) { *err = "cannot hash ciphertext"; DeleteFileW(dstPath.c_str()); return false; }
    if (static_cast<unsigned long long>(*outSize) > 0xffffffffULL) { *err = "encrypted model exceeds client size limit"; DeleteFileW(dstPath.c_str()); return false; }
    *keyHex = HexOf(key.data(), key.size());
    SecureZeroMemory(key.data(), key.size());
    return true;
    VMP_END();
}

// -------------------------------------------------------------------- http --

struct HttpResult { bool ok = false; DWORD status = 0; std::string body; std::string error; };

static HttpResult HttpPostJson(const std::string& baseUrl, const std::string& path,
                               const std::vector<std::pair<std::string, std::string>>& headers,
                               const std::string& body) {
    HttpResult r;
    const std::string kPin = APOTH_PIN;
    if (!kPin.empty()) {
        std::string vendor, token;
        for (const auto& h : headers) { if (h.first == "X-Vendor-ID") vendor = h.second; else if (h.first == "X-Vendor-Token") token = h.second; else { r.error = "unsupported_header"; return r; } }
        const auto p = pinned_http::Call(baseUrl, "POST", path, kPin, "", vendor, token, body);
        r.ok = p.ok; r.status = p.status; r.body = p.body; r.error = p.error; return r;
    }
    std::wstring url = Widen(baseUrl);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    wchar_t basePath[1024] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 255;
    uc.lpszUrlPath = basePath; uc.dwUrlPathLength = 1023;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) { r.error = "invalid server url"; return r; }
    const bool https = uc.nScheme == INTERNET_SCHEME_HTTPS;
    if (!https) { r.error = "HTTPS required"; return r; }

    HINTERNET hs = WinHttpOpen(L"ApotheosisModelTool/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hs) { r.error = "winhttp init failed"; return r; }
    HINTERNET hc = WinHttpConnect(hs, std::wstring(host, uc.dwHostNameLength).c_str(), uc.nPort, 0);
    if (!hc) { r.error = "connect failed"; WinHttpCloseHandle(hs); return r; }
    std::wstring full = std::wstring(basePath, uc.dwUrlPathLength) + Widen(path);
    HINTERNET hr = WinHttpOpenRequest(hc, L"POST", full.c_str(), nullptr, WINHTTP_NO_REFERER,
                                      WINHTTP_DEFAULT_ACCEPT_TYPES, https ? WINHTTP_FLAG_SECURE : 0);
    if (!hr) { r.error = "request creation failed"; WinHttpCloseHandle(hc); WinHttpCloseHandle(hs); return r; }
    DWORD disable = WINHTTP_DISABLE_REDIRECTS;
    if (!WinHttpSetOption(hr, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable))) {
        r.error = "cannot disable redirects";
        WinHttpCloseHandle(hr); WinHttpCloseHandle(hc); WinHttpCloseHandle(hs);
        return r;
    }

    std::wstring head = L"Content-Type: application/json\r\n";
    for (const auto& h : headers) head += Widen(h.first) + L": " + Widen(h.second) + L"\r\n";
    WinHttpAddRequestHeaders(hr, head.c_str(), (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
    BOOL sent = WinHttpSendRequest(hr, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                   const_cast<char*>(body.data()), (DWORD)body.size(), (DWORD)body.size(), 0);
    if (sent && WinHttpReceiveResponse(hr, nullptr)) {
        DWORD status = 0, len = sizeof(status);
        WinHttpQueryHeaders(hr, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &len, WINHTTP_NO_HEADER_INDEX);
        r.status = status;
        DWORD avail = 0;
        do {
            avail = 0;
            if (!WinHttpQueryDataAvailable(hr, &avail) || avail == 0) break;
            std::string chunk(avail, '\0');
            DWORD got = 0;
            if (!WinHttpReadData(hr, chunk.data(), avail, &got)) break;
            chunk.resize(got);
            r.body += chunk;
        } while (avail > 0);
        r.ok = status == 200;
    } else {
        r.error = "network request failed";
    }
    WinHttpCloseHandle(hr); WinHttpCloseHandle(hc); WinHttpCloseHandle(hs);
    return r;
}

// ---------------------------------------------------------------- ui state ---

HWND g_hwnd = nullptr;
HWND g_server = nullptr, g_vendorId = nullptr, g_token = nullptr;
HWND g_file = nullptr, g_modelId = nullptr, g_modelName = nullptr, g_version = nullptr;
HWND g_accounts = nullptr, g_days = nullptr, g_log = nullptr;
HFONT g_uiFont = nullptr, g_logFont = nullptr;
HBRUSH g_editBrush = nullptr;
ULONG_PTR g_gdi = 0;
Font *g_fTitle = nullptr, *g_fBody = nullptr, *g_fSmall = nullptr, *g_fBtn = nullptr;

std::string g_keyHex, g_shaHex;
std::string g_encryptedModelId;
long long g_outSize = 0;
std::wstring g_apomPath, g_sourcePath;

RECT g_rcPasteCfg{}, g_rcEncrypt{}, g_rcRegister{}, g_rcGrant{}, g_rcPick{}, g_rcClose{};
bool g_loadingSettings=true;
std::wstring g_settingsPathOverride;
std::wstring SettingsPath(){
    if(!g_settingsPathOverride.empty())return g_settingsPathOverride;
    wchar_t overridePath[32768]{};const DWORD overrideLength=GetEnvironmentVariableW(L"APOTH_MODELTOOL_SETTINGS_PATH",overridePath,32768);
    if(overrideLength>0&&overrideLength<32768)return std::wstring(overridePath,overrideLength);
    wchar_t executable[32768]{};const DWORD length=GetModuleFileNameW(nullptr,executable,32768);
    std::wstring path(executable,length);const auto slash=path.find_last_of(L"\\/");
    return (slash==std::wstring::npos?L"":path.substr(0,slash+1))+L"ApotheosisModelTool.ini";
}
std::vector<std::pair<const wchar_t*,HWND>> SettingsFields(){
    return {{L"vendor_id",g_vendorId},{L"token",g_token}};
}
bool SaveUISettings(){
    if(g_loadingSettings||!g_vendorId||!g_token)return true;
    const std::wstring path=SettingsPath();
    modeltool_settings::Values values;for(const auto& [key,field]:SettingsFields())values[key]=Widen(GetText(field));
    if(!modeltool_settings::save(path,values))return false;
    for(const wchar_t* legacyKey:{L"source_file",L"model_id",L"model_name",L"version",L"accounts",L"days"})
        WritePrivateProfileStringW(L"settings",legacyKey,nullptr,path.c_str());
    WritePrivateProfileStringW(nullptr,nullptr,nullptr,path.c_str());
    return true;
}
void LoadUISettings(){
    g_loadingSettings=true;std::vector<std::wstring> keys;for(const auto& item:SettingsFields())keys.push_back(item.first);
    const auto values=modeltool_settings::load(SettingsPath(),keys);
    for(const auto& [key,field]:SettingsFields())if(const auto found=values.find(key);found!=values.end())SetText(field,found->second);
    g_loadingSettings=false;
}

void Log(const std::wstring& line) {
    std::wstring cur;
    int len = GetWindowTextLengthW(g_log);
    if (len > 0) {
        std::wstring buf((size_t)len + 1, L'\0');
        GetWindowTextW(g_log, buf.data(), len + 1);
        buf.resize((size_t)len);
        cur = buf;
    }
    cur += line + L"\r\n\r\n";
    SetWindowTextW(g_log, cur.c_str());
    SendMessageW(g_log, EM_SETSEL, (WPARAM)-1, (LPARAM)-1);
    SendMessageW(g_log, EM_SCROLLCARET, 0, 0);
}

// --------------------------------------------------------------- actions -----

void PasteConfigCode() {
    if (!OpenClipboard(g_hwnd)) { Log(L"✗ 无法打开剪贴板"); return; }
    std::wstring clip;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* p = static_cast<const wchar_t*>(GlobalLock(h))) {
            clip = p;
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    std::string raw = Narrow(clip);
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\r' || raw.front() == '\n' || raw.front() == '\t')) raw.erase(raw.begin());
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\r' || raw.back() == '\n' || raw.back() == '\t')) raw.pop_back();
    const std::string prefix = "APOTH-V1:";
    if (raw.rfind(prefix, 0) != 0) {
        Log(L"✗ 剪贴板不是有效的模型商配置码（应以 APOTH-V1: 开头）");
        return;
    }
    const size_t sep = raw.find(':', prefix.size());
    if (sep == std::string::npos) {
        Log(L"✗ 配置码格式不完整");
        return;
    }
    const std::string vid = raw.substr(prefix.size(), sep - prefix.size());
    const std::string tok = raw.substr(sep + 1);
    if (vid.empty() || tok.size() != 64) {
        Log(L"✗ 配置码中的模型商 ID 或令牌长度不正确");
        return;
    }
    g_loadingSettings = true;
    SetText(g_vendorId, Widen(vid));
    SetText(g_token, Widen(tok));
    g_loadingSettings = false;
    SaveUISettings();
    Log(L"✓ 已导入并记住模型商配置码（" + Widen(vid) + L"），下次打开自动恢复，无需重复填写");
}

void PickFile() {
    wchar_t path[MAX_PATH * 2] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = L"模型文件 (*.onnx;*.engine)\0*.onnx;*.engine\0所有文件\0*.*\0";
    ofn.lpstrFile = path;
    ofn.nMaxFile = MAX_PATH * 2;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&ofn)) {
        SetText(g_file, path);
        std::wstring p = path;
        size_t slash = p.find_last_of(L"\\/");
        std::wstring base = slash == std::wstring::npos ? p : p.substr(slash + 1);
        size_t dot = base.find_last_of(L'.');
        std::wstring stem = dot == std::wstring::npos ? base : base.substr(0, dot);
        std::string safeStem;
        for (char c : Narrow(stem)) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') {
                safeStem.push_back(c);
            }
        }
        if (safeStem.empty()) safeStem = "model";
        SYSTEMTIME st{};
        GetLocalTime(&st);
        char stamp[32] = {};
        _snprintf_s(stamp, sizeof(stamp), _TRUNCATE, "_%02u%02u%02u%02u", st.wMonth, st.wDay, st.wHour, st.wMinute);
        SetText(g_modelId, Widen("m_" + safeStem + stamp));
        SetText(g_modelName, stem);
    }
}

bool DoEncrypt() {
    const std::wstring src = Widen(GetText(g_file));
    const std::string modelId = GetText(g_modelId);
    if (src.empty()) { Log(L"✗ 先选模型文件"); return false; }
    if (!ValidModelID(modelId)) { Log(L"✗ 模型 ID 须为字母、数字、点、下划线或短横线，最长 128 字节"); return false; }
    std::wstring lower = src;
    std::transform(lower.begin(), lower.end(), lower.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
    if (!(lower.size() >= 5 && lower.substr(lower.size()-5) == L".onnx") &&
        !(lower.size() >= 7 && lower.substr(lower.size()-7) == L".engine")) { Log(L"✗ 仅支持 .onnx 或 .engine 文件"); return false; }

    std::wstring outPath = src + L".apom";
    g_keyHex.clear(); g_shaHex.clear(); g_apomPath.clear(); g_sourcePath.clear(); g_encryptedModelId.clear(); g_outSize = 0;
    std::string err;
    if (!EncryptModel(src, outPath, modelId, &g_keyHex, &g_shaHex, &g_outSize, &err)) {
        Log(L"✗ 加密失败：" + Widen(err));
        return false;
    }
    g_apomPath = outPath;
    g_sourcePath = src;
    g_encryptedModelId = modelId;
    wchar_t sizeBuf[64] = {};
    _snwprintf_s(sizeBuf, _TRUNCATE, L"%.1f MB", (double)g_outSize / (1024.0 * 1024.0));
    Log(L"✓ 加密完成");
    Log(L"  输出：" + outPath);
    Log(Widen("  model_id   : " + modelId));
    Log(Widen("  sha256     : " + g_shaHex));
    Log(L"  size       : " + std::wstring(sizeBuf));
    Log(L"  把 .apom 发给被授权的客户，让他放进 客户端\\app\\models\\");
    return true;
}

bool AccountsJson(std::string* result) {
    const std::string rawDays = GetText(g_days);
    char* dEnd = nullptr;
    long defaultDays = rawDays.empty() ? 30 : strtol(rawDays.c_str(), &dEnd, 10);
    if ((!rawDays.empty() && (!dEnd || *dEnd)) || defaultDays < 1 || defaultDays > 3650) return false;

    std::string raw = GetText(g_accounts);
    // 支持中文逗号、分号、空格、换行分隔
    for (size_t pos = 0; (pos = raw.find("\xEF\xBC\x8C", pos)) != std::string::npos; ) raw.replace(pos, 3, ",");
    for (size_t pos = 0; (pos = raw.find("\xEF\xBC\x9B", pos)) != std::string::npos; ) raw.replace(pos, 3, ",");
    for (char& c : raw) {
        if (c == ';' || c == ' ' || c == '\t' || c == '\r' || c == '\n') c = ',';
    }

    std::string out = "[";
    bool first = true;
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t comma = raw.find(',', pos);
        std::string item = raw.substr(pos, comma == std::string::npos ? std::string::npos : comma - pos);
        pos = comma == std::string::npos ? raw.size() : comma + 1;
        if (item.empty()) continue;
        size_t colon = item.find(':');
        std::string user = colon == std::string::npos ? item : item.substr(0, colon);
        long count = defaultDays;
        if (colon != std::string::npos) {
            std::string days = item.substr(colon + 1);
            char* end = nullptr;
            count = strtol(days.c_str(), &end, 10);
            if (days.empty() || !end || *end || count < 1 || count > 3650) return false;
        }
        if (user.empty()) return false;
        if (!first) out += ",";
        out += "{\"username\":\"" + JsonEscape(user) + "\",\"days\":" + std::to_string(count) + "}";
        first = false;
    }
    out += "]";
    *result = out; return true;
}

void DoRegister() {
    SaveUISettings();
    const std::string server = kServerUrl;
    const std::string vendor = GetText(g_vendorId);
    const std::string token = GetText(g_token);
    const std::string modelId = GetText(g_modelId);
    const std::string name = GetText(g_modelName);
    const std::string version = GetText(g_version);
    if (g_keyHex.empty()) { Log(L"✗ 先点「加密」生成密钥"); return; }
    if (server.empty() || vendor.empty() || token.empty()) { Log(L"✗ 服务器 / Vendor ID / Token 都要填"); return; }
    if (name.empty()) { Log(L"✗ 模型名称不能为空"); return; }
    if (modelId != g_encryptedModelId || Widen(GetText(g_file)) != g_sourcePath) { Log(L"✗ 模型文件或 ID 已改变，请重新加密"); return; }
    std::string actualHash, licenses; long long actualSize = 0;
    if (!Sha256File(g_apomPath, &actualHash, &actualSize) || actualHash != g_shaHex || actualSize != g_outSize) { Log(L"✗ 加密文件已改变或不可读，请重新加密"); return; }
    if (!AccountsJson(&licenses)) { Log(L"✗ 授权账号格式或天数不正确"); return; }

    char sizeNum[32] = {};
    _snprintf_s(sizeNum, sizeof(sizeNum), _TRUNCATE, "%lld", g_outSize);
    const std::string body = "{\"model\":{\"id\":\"" + JsonEscape(modelId) + "\",\"name\":\"" + JsonEscape(name) + "\",\"version\":\"" +
                             JsonEscape(version.empty() ? "1.0" : version) + "\",\"size\":" + sizeNum +
                             ",\"sha256\":\"" + g_shaHex + "\",\"key\":\"" + g_keyHex + "\",\"note\":\"\"}," +
                             "\"licenses\":" + licenses + "}";
    HttpResult r = HttpPostJson(server, "/v1/vendor/register",
                                {{"X-Vendor-ID", vendor}, {"X-Vendor-Token", token}}, body);
    if (!r.ok) {
        Log(L"✗ 登记失败 HTTP " + std::to_wstring(r.status) + L" " + Widen(r.error));
        if (!r.body.empty()) Log(Widen(r.body));
        return;
    }
    Log(L"✓ 已登记到服务端");
    Log(Widen(r.body));
}

void DoEncryptAndRegister() {
    if (g_keyHex.empty() || GetText(g_modelId) != g_encryptedModelId || Widen(GetText(g_file)) != g_sourcePath) {
        if (!DoEncrypt()) return;
    }
    DoRegister();
}

void DoGrant() {
    SaveUISettings();
    const std::string server = kServerUrl;
    const std::string vendor = GetText(g_vendorId);
    const std::string token = GetText(g_token);
    const std::string modelId = GetText(g_modelId);
    if (server.empty() || vendor.empty() || token.empty() || !ValidModelID(modelId)) {
        Log(L"✗ 服务器 / Vendor ID / Token / 模型 ID 都要填");
        return;
    }
    std::string licenses;
    if (!AccountsJson(&licenses) || licenses == "[]") { Log(L"✗ 请填写有效的授权账号及天数"); return; }
    const std::string body = "{\"model_id\":\"" + JsonEscape(modelId) + "\",\"licenses\":" + licenses + "}";
    HttpResult r = HttpPostJson(server, "/v1/vendor/grant",
                                {{"X-Vendor-ID", vendor}, {"X-Vendor-Token", token}}, body);
    if (!r.ok) {
        Log(L"✗ 授权失败 HTTP " + std::to_wstring(r.status) + L" " + Widen(r.error));
        if (!r.body.empty()) Log(Widen(r.body));
        return;
    }
    Log(L"✓ 已追加授权");
    Log(Widen(r.body));
}

// ------------------------------------------------------------------ paint ---

void DrawLabel(Graphics& g, const wchar_t* text, float x, float y) {
    SolidBrush b(Color(255, 164, 158, 144));
    g.DrawString(text, -1, g_fSmall, PointF(x, y), &b);
}

void FillRound(Graphics& g, RectF r, float radius, Color c) {
    GraphicsPath p;
    const float d = radius * 2;
    p.AddArc(r.X, r.Y, d, d, 180, 90);
    p.AddArc(r.GetRight() - d, r.Y, d, d, 270, 90);
    p.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0, 90);
    p.AddArc(r.X, r.GetBottom() - d, d, d, 90, 90);
    p.CloseFigure();
    SolidBrush b(c);
    g.FillPath(&b, &p);
}
void StrokeRound(Graphics& g, RectF r, float radius, Color c, float w) {
    GraphicsPath p;
    const float d = radius * 2;
    p.AddArc(r.X, r.Y, d, d, 180, 90);
    p.AddArc(r.GetRight() - d, r.Y, d, d, 270, 90);
    p.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0, 90);
    p.AddArc(r.X, r.GetBottom() - d, d, d, 90, 90);
    p.CloseFigure();
    Pen pen(c, w);
    g.DrawPath(&pen, &p);
}

void DrawButton(Graphics& g, RECT rc, const wchar_t* text, bool primary) {
    RectF r((REAL)rc.left, (REAL)rc.top, (REAL)(rc.right - rc.left), (REAL)(rc.bottom - rc.top));
    if (primary) {
        LinearGradientBrush grad(PointF(r.X, r.Y), PointF(r.X, r.GetBottom()),
                                 Color(255, 233, 205, 138), Color(255, 185, 149, 76));
        GraphicsPath p;
        const float d = 18.f;
        p.AddArc(r.X, r.Y, d, d, 180, 90);
        p.AddArc(r.GetRight() - d, r.Y, d, d, 270, 90);
        p.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0, 90);
        p.AddArc(r.X, r.GetBottom() - d, d, d, 90, 90);
        p.CloseFigure();
        g.FillPath(&grad, &p);
        SolidBrush b(Color(255, 25, 25, 28));
        StringFormat f;
        f.SetAlignment(StringAlignmentCenter);
        f.SetLineAlignment(StringAlignmentCenter);
        g.DrawString(text, -1, g_fBtn, r, &f, &b);
    } else {
        FillRound(g, r, 9.f, Color(255, 34, 34, 38));
        StrokeRound(g, r, 9.f, Color(255, 58, 56, 50), 1.f);
        SolidBrush b(Color(255, 220, 215, 202));
        StringFormat f;
        f.SetAlignment(StringAlignmentCenter);
        f.SetLineAlignment(StringAlignmentCenter);
        g.DrawString(text, -1, g_fBtn, r, &f, &b);
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_COMMAND:
        if(HIWORD(wp)==EN_CHANGE&&(LOWORD(wp)==2||LOWORD(wp)==3)&&!g_loadingSettings)SetTimer(hwnd,301,350,nullptr);
        break;
    case WM_TIMER:
        if(wp==301){KillTimer(hwnd,301);if(!SaveUISettings())Log(L"配置保存失败，请确认程序目录可写。");return 0;}
        break;
    case WM_CLOSE:
        KillTimer(hwnd,301);SaveUISettings();DestroyWindow(hwnd);return 0;
    case WM_CREATE:
        g_rcClose = RECT{kWidth - 44, 12, kWidth - 16, 40};
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_NCHITTEST: {
        LRESULT hit = DefWindowProcW(hwnd, msg, wp, lp);
        if (hit == HTCLIENT) {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(hwnd, &pt);
            if (PtInRect(&g_rcClose, pt)) return HTCLIENT;
            if (pt.y < 56) return HTCAPTION;
        }
        return hit;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        SetTextColor(dc, RGB(240, 237, 230));
        SetBkColor(dc, RGB(20, 20, 23));
        return (LRESULT)g_editBrush;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc;
        GetClientRect(hwnd, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
        {
            Graphics g(mem);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
            LinearGradientBrush bg(PointF(0, 0), PointF(0, (REAL)rc.bottom),
                                   Color(255, 18, 18, 21), Color(255, 10, 10, 12));
            g.FillRectangle(&bg, 0, 0, rc.right, rc.bottom);

            SolidBrush title(Color(255, 240, 237, 230));
            g.DrawString(L"模型加密授权器", -1, g_fTitle, PointF(24, 18), &title);
            SolidBrush sub(Color(255, 109, 104, 95));
            g.DrawString(L"本地加密 · 服务端只存密钥与授权", -1, g_fSmall, PointF(26, 50), &sub);

            // 分区块
            FillRound(g, RectF(20, 78, 860, 236), 12.f, Color(255, 25, 25, 28));
            StrokeRound(g, RectF(20, 78, 860, 236), 12.f, Color(255, 44, 42, 38), 1.f);
            FillRound(g, RectF(20, 326, 860, 96), 12.f, Color(255, 25, 25, 28));
            StrokeRound(g, RectF(20, 326, 860, 96), 12.f, Color(255, 44, 42, 38), 1.f);

            DrawLabel(g, L"Vendor ID", 40, 92);
            DrawLabel(g, L"Vendor Token（粘贴配置码一次即自动保存）", 320, 92);
            DrawLabel(g, L"模型文件", 40, 158);
            DrawLabel(g, L"模型 ID（自动生成）", 40, 220);
            DrawLabel(g, L"名称", 320, 220);
            DrawLabel(g, L"版本", 620, 220);
            DrawLabel(g, L"授权账号（直接填用户名，逗号/空格分隔，留空仅登记）", 40, 340);
            DrawLabel(g, L"默认天数", 700, 340);

            DrawButton(g, g_rcPasteCfg, L"粘贴配置码", false);
            DrawButton(g, g_rcPick, L"选择…", false);
            DrawButton(g, g_rcRegister, L"一键加密并登记", true);
            DrawButton(g, g_rcEncrypt, L"仅加密", false);
            DrawButton(g, g_rcGrant, L"追加授权", false);

            Pen close(Color(180, 164, 158, 144), 1.6f);
            g.DrawLine(&close, (REAL)g_rcClose.left + 6, (REAL)g_rcClose.top + 6,
                       (REAL)g_rcClose.right - 6, (REAL)g_rcClose.bottom - 6);
            g.DrawLine(&close, (REAL)g_rcClose.right - 6, (REAL)g_rcClose.top + 6,
                       (REAL)g_rcClose.left + 6, (REAL)g_rcClose.bottom - 6);
        }
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_LBUTTONUP: {
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (PtInRect(&g_rcClose, pt)) { PostMessageW(hwnd, WM_CLOSE, 0, 0); return 0; }
        if (PtInRect(&g_rcPasteCfg, pt)) { PasteConfigCode(); return 0; }
        if (PtInRect(&g_rcPick, pt)) { PickFile(); return 0; }
        if (PtInRect(&g_rcEncrypt, pt)) { DoEncrypt(); return 0; }
        if (PtInRect(&g_rcRegister, pt)) { DoEncryptAndRegister(); return 0; }
        if (PtInRect(&g_rcGrant, pt)) { DoGrant(); return 0; }
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static HWND MakeEdit(HWND parent, int id, int x, int y, int w, int h, bool multiline = false, bool password = false) {
    DWORD style = WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL;
    if (multiline) style = WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_READONLY | WS_VSCROLL | ES_AUTOVSCROLL;
    if (password) style |= ES_PASSWORD;
    HWND e = CreateWindowExW(0, L"EDIT", L"", style, x, y, w, h, parent, (HMENU)(INT_PTR)id, nullptr, nullptr);
    SendMessageW(e, WM_SETFONT, (WPARAM)(multiline ? g_logFont : g_uiFont), TRUE);
    SendMessageW(e, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(6, 6));
    return e;
}


// --selftest：加密一段数据 → 解回首块比对，验证容器与 GCM 参数正确。
static int RunSelfTest() {
    wchar_t dir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, dir);
    wchar_t tempName[MAX_PATH] = {};
    if (!GetTempFileNameW(dir, L"apo", 0, tempName)) return 1;
    const std::wstring src = tempName;
    const std::wstring dst = src + L".apom";
    std::vector<unsigned char> payload(300000);
    for (size_t i = 0; i < payload.size(); ++i) payload[i] = (unsigned char)(i * 7 + 3);
    HANDLE f = CreateFileW(src.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD w = 0;
    WriteFile(f, payload.data(), (DWORD)payload.size(), &w, nullptr);
    CloseHandle(f);

    std::string keyHex, shaHex, err;
    long long size = 0;
    if (!EncryptModel(src, dst, "m_selftest", &keyHex, &shaHex, &size, &err)) {
        printf("selftest encrypt failed: %s\n", err.c_str());
        return 1;
    }
    std::string secondKey, secondHash, secondErr, afterHash;
    long long secondSize = 0, afterSize = 0;
    const bool refusedOverwrite = !EncryptModel(src, dst, "m_selftest", &secondKey, &secondHash, &secondSize, &secondErr) &&
        Sha256File(dst, &afterHash, &afterSize) && afterHash == shaHex && afterSize == size;
    const bool validationOK = ValidModelID("model-1.onnx") && !ValidModelID("model\"x") && JsonEscape("x\"\\\n") == "x\\\"\\\\\\u000a";
    // 解首块
    HANDLE in = CreateFileW(dst.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    std::vector<unsigned char> head(19 + 10);
    DWORD got = 0;
    ReadFile(in, head.data(), (DWORD)head.size(), &got, nullptr);
    unsigned char lenBuf[4] = {};
    ReadFile(in, lenBuf, 4, &got, nullptr);
    unsigned int recLen = (unsigned)lenBuf[0] | ((unsigned)lenBuf[1] << 8) |
                          ((unsigned)lenBuf[2] << 16) | ((unsigned)lenBuf[3] << 24);
    std::vector<unsigned char> rec(recLen);
    ReadFile(in, rec.data(), recLen, &got, nullptr);
    CloseHandle(in);

    std::vector<unsigned char> key(32);
    for (int i = 0; i < 32; ++i) key[i] = (unsigned char)strtoul(keyHex.substr(i * 2, 2).c_str(), nullptr, 16);

    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_KEY_HANDLE hkey = nullptr;
    BCRYPT_ALG_HANDLE _ = nullptr;
    bool ok = BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0));
    const wchar_t* mode = BCRYPT_CHAIN_MODE_GCM;
    ok = ok && BCRYPT_SUCCESS(BCryptSetProperty(alg, BCRYPT_CHAINING_MODE,
        reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(mode)), sizeof(BCRYPT_CHAIN_MODE_GCM), 0));
    ok = ok && BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(alg, &hkey, nullptr, 0, key.data(), 32, 0));
    std::vector<unsigned char> plain(recLen - 28);
    if (ok) {
        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
        BCRYPT_INIT_AUTH_MODE_INFO(info);
        info.pbNonce = rec.data();
        info.cbNonce = 12;
        info.pbTag = rec.data() + recLen - 16;
        info.cbTag = 16;
        const std::string aad = "m_selftest|0";
        info.pbAuthData = reinterpret_cast<PUCHAR>(const_cast<char*>(aad.data()));
        info.cbAuthData = (ULONG)aad.size();
        ULONG done = 0;
        ok = BCRYPT_SUCCESS(BCryptDecrypt(hkey, rec.data() + 12, recLen - 28, &info, nullptr, 0,
                                          plain.data(), (ULONG)plain.size(), &done, 0));
        plain.resize(done);
    }
    if (hkey) BCryptDestroyKey(hkey);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);

    const bool match = ok && refusedOverwrite && validationOK && plain.size() == payload.size() &&
                       memcmp(plain.data(), payload.data(), plain.size()) == 0;
    printf("selftest: %s model_id=m_selftest sha256=%s size=%lld\n", match ? "PASS" : "FAIL",
           shaHex.c_str(), size);
    DeleteFileW(src.c_str());
    DeleteFileW(dst.c_str());
    return match ? 0 : 1;
}
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int) {
    if (wcsstr(GetCommandLineW(), L"--selftest")) {
        return RunSelfTest();
    }
    if (auto setCtx = reinterpret_cast<BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT)>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"))) {
        setCtx(reinterpret_cast<DPI_AWARENESS_CONTEXT>(-4));
    }
    GdiplusStartupInput gsi;
    GdiplusStartup(&g_gdi, &gsi, nullptr);
    g_fTitle = new Font(L"Microsoft YaHei UI", 17.f, FontStyleBold, UnitPixel);
    g_fBody = new Font(L"Microsoft YaHei UI", 12.f, FontStyleRegular, UnitPixel);
    g_fSmall = new Font(L"Microsoft YaHei UI", 10.5f, FontStyleRegular, UnitPixel);
    g_fBtn = new Font(L"Microsoft YaHei UI", 12.5f, FontStyleBold, UnitPixel);
    g_uiFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    g_logFont = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                            FIXED_PITCH | FF_MODERN, L"Consolas");
    g_editBrush = CreateSolidBrush(RGB(20, 20, 23));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"ApotheosisModelTool";
    RegisterClassExW(&wc);

    const int x = (GetSystemMetrics(SM_CXSCREEN) - kWidth) / 2;
    const int y = (GetSystemMetrics(SM_CYSCREEN) - kHeight) / 2;
    g_hwnd = CreateWindowExW(WS_EX_APPWINDOW, L"ApotheosisModelTool", kTitle,
                             WS_POPUP | WS_MINIMIZEBOX, x, y, kWidth, kHeight, nullptr, nullptr, inst, nullptr);
    if (!g_hwnd) return 1;
    MARGINS margins{1, 1, 1, 1};
    DwmExtendFrameIntoClientArea(g_hwnd, &margins);

    // 服务器地址不显示（写死在 kServerUrl）
    g_vendorId = MakeEdit(g_hwnd, 2, 40, 112, 260, 26);
    g_token = MakeEdit(g_hwnd, 3, 320, 112, 360, 26, false, true);
    g_file = MakeEdit(g_hwnd, 4, 40, 178, 640, 26);
    g_modelId = MakeEdit(g_hwnd, 5, 40, 240, 260, 26);
    g_modelName = MakeEdit(g_hwnd, 6, 320, 240, 280, 26);
    g_version = MakeEdit(g_hwnd, 7, 620, 240, 120, 26);
    g_accounts = MakeEdit(g_hwnd, 8, 40, 360, 640, 26);
    g_days = MakeEdit(g_hwnd, 10, 700, 360, 160, 26);
    g_log = MakeEdit(g_hwnd, 9, 20, 440, 860, 216, true);

    g_rcPasteCfg = RECT{696, 110, 830, 140};
    g_rcPick = RECT{696, 176, 830, 206};
    g_rcRegister = RECT{40, 396, 220, 430};
    g_rcEncrypt = RECT{232, 396, 336, 430};
    g_rcGrant = RECT{348, 396, 476, 430};

    SetText(g_version, L"1.0");
    SetText(g_days, L"30");
    LoadUISettings();
    if (GetText(g_days).empty()) SetText(g_days, L"30");

    Log(L"① 首次使用：点「粘贴配置码」一次导入（以后自动记住）");
    Log(L"② 选模型 → 填用户名与默认天数（或留空去后台开全员自动）→ 点「一键加密并登记」");
    Log(L"③ 已有模型加人：填用户名和天数后点「追加授权」");

    ShowWindow(g_hwnd, SW_SHOW);
    SetForegroundWindow(g_hwnd);
    SetFocus(g_file);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    GdiplusShutdown(g_gdi);
    return 0;
}
