#include "Api.h"
#ifdef BH_WITH_VMP
#include "VMProtectSDK.h"
#pragma comment(lib, "VMProtectSDK64.lib")
#define VMP_BEGIN(k, n) VMProtectBegin##k(n)
#define VMP_END() VMProtectEnd()
struct LauncherVmpStrA {
    const char* p = nullptr;
    explicit LauncherVmpStrA(const char* raw) : p(VMProtectDecryptStringA(raw)) {}
    ~LauncherVmpStrA() { if (p) VMProtectFreeString(p); }
    std::string str() const { return p ? std::string(p) : std::string(); }
    LauncherVmpStrA(const LauncherVmpStrA&) = delete;
    LauncherVmpStrA& operator=(const LauncherVmpStrA&) = delete;
};
#define L_VMP_STR(s) (LauncherVmpStrA(s).str())
#else
#define VMP_BEGIN(k, n) ((void)0)
#define VMP_END() ((void)0)
#define L_VMP_STR(s) std::string(s)
#endif

#include <bcrypt.h>
#include <winhttp.h>
#include <wincrypt.h>


#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <algorithm>
#include <string>
#include <vector>

#include "Json.h"
#include "Vmp.h"
#include "../../../shared/pinnedtls/pinned_http.h"

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "advapi32.lib")

#ifndef APOTH_K1
#define APOTH_K1 ""
#endif
#ifndef APOTH_PIN
#define APOTH_PIN ""
#endif
#ifndef APOTH_RESP_PUB
#define APOTH_RESP_PUB ""
#endif
#ifndef APOTH_SERVER
#define APOTH_SERVER "https://43.142.96.150:8443"
#endif

namespace api {

static bool LoginInner(const Config& cfg, const std::string& user, const std::string& pass,
                       std::string* session, std::vector<VersionItem>* versions, std::string* error);
namespace {

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::string Hex(const unsigned char* p, size_t n) {
    static const char* k = "0123456789abcdef";
    std::string out(n * 2, '0');
    for (size_t i = 0; i < n; ++i) {
        out[i * 2] = k[p[i] >> 4];
        out[i * 2 + 1] = k[p[i] & 0xF];
    }
    return out;
}

bool Hmac(const std::string& key, const std::string& data, std::string* hexOut) {
    VMP_BEGIN(Virtualization, "envelope_hmac");
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr,
                                                    BCRYPT_ALG_HANDLE_HMAC_FLAG))) {
        return false;
    }
    BCRYPT_HASH_HANDLE h = nullptr;
    if (!BCRYPT_SUCCESS(BCryptCreateHash(alg, &h, nullptr, 0,
                                         reinterpret_cast<PUCHAR>(const_cast<char*>(key.data())),
                                         (ULONG)key.size(), 0))) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return false;
    }
    unsigned char digest[32] = {};
    NTSTATUS st = BCryptHashData(h, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),
                                 (ULONG)data.size(), 0);
    if (BCRYPT_SUCCESS(st)) st = BCryptFinishHash(h, digest, sizeof(digest), 0);
    BCryptDestroyHash(h);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (!BCRYPT_SUCCESS(st)) return false;
    *hexOut = Hex(digest, sizeof(digest));
    return true;
    VMP_END();
}

bool Sha256Bytes(const std::string& data, std::vector<unsigned char>* out32);

std::string Sha256HexOf(const std::string& data) {
    std::vector<unsigned char> digest;
    if (!Sha256Bytes(data, &digest)) return {};
    std::string hex;
    static const char* k = "0123456789abcdef";
    for (unsigned char c : digest) { hex.push_back(k[c >> 4]); hex.push_back(k[c & 0xF]); }
    return hex;
}

std::string Base64UrlDecodeLocal(const std::string& in) {
    static const std::string kAlphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    int table[256];
    for (int i = 0; i < 256; ++i) table[i] = -1;
    for (size_t i = 0; i < kAlphabet.size(); ++i) table[(unsigned char)kAlphabet[i]] = (int)i;
    std::string out;
    int buffer = 0, bits = 0;
    for (char c : in) {
        if (c == '=') continue;
        const int v = table[(unsigned char)c];
        if (v < 0) continue;
        buffer = (buffer << 6) | v;
        bits += 6;
        if (bits >= 8) { bits -= 8; out.push_back((char)((buffer >> bits) & 0xFF)); }
    }
    return out;
}

std::string g_pubkey;  // 由 LoadConfig 填入

bool Sha256Bytes(const std::string& data, std::vector<unsigned char>* out32) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) return false;
    out32->assign(32, 0);
    const bool ok = BCRYPT_SUCCESS(BCryptHash(alg, nullptr, 0,
                                              reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),
                                              (ULONG)data.size(), out32->data(), 32));
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

// 响应验签：ECDSA P-256（公钥公开，泄漏也伪造不了服务端响应）
bool VerifyResponseSig(const std::string& pubkeyHex, const std::string& body, const std::string& sigB64) {
    VMP_BEGIN(Ultra, "resp_verify");
    if (pubkeyHex.size() != 130 || sigB64.empty()) return false;
    auto unhex = [](const std::string& h, std::vector<unsigned char>* out) {
        out->clear();
        if (h.size() % 2) return false;
        for (size_t i = 0; i < h.size(); i += 2) {
            char* end = nullptr;
            const long v = strtol(h.substr(i, 2).c_str(), &end, 16);
            if (!end || *end) return false;
            out->push_back(static_cast<unsigned char>(v));
        }
        return true;
    };
    std::vector<unsigned char> pub;
    if (!unhex(pubkeyHex, &pub) || pub.size() != 65 || pub[0] != 0x04) return false;
    std::vector<unsigned char> sig;
    if (!unhex(sigB64, &sig) || sig.size() != 64) {
        // base64url 兜底
        sig.clear();
        const std::string dec = Base64UrlDecodeLocal(sigB64);
        if (dec.size() != 64) return false;
        sig.assign(dec.begin(), dec.end());
    }
    std::vector<unsigned char> digest;
    if (!Sha256Bytes(body, &digest)) return false;

    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_ECDSA_P256_ALGORITHM, nullptr, 0))) return false;
    BCRYPT_ECCKEY_BLOB hdr{};
    hdr.dwMagic = BCRYPT_ECDSA_PUBLIC_P256_MAGIC;
    hdr.cbKey = 32;
    std::vector<unsigned char> blob(sizeof(hdr) + 64);
    memcpy(blob.data(), &hdr, sizeof(hdr));
    memcpy(blob.data() + sizeof(hdr), pub.data() + 1, 64);
    BCRYPT_KEY_HANDLE key = nullptr;
    bool ok = BCRYPT_SUCCESS(BCryptImportKeyPair(alg, nullptr, BCRYPT_ECCPUBLIC_BLOB, &key,
                                                 blob.data(), (ULONG)blob.size(), 0));
    if (ok) {
        ok = BCRYPT_SUCCESS(BCryptVerifySignature(key, nullptr, digest.data(), (ULONG)digest.size(),
                                                  sig.data(), (ULONG)sig.size(), 0));
    }
    if (key) BCryptDestroyKey(key);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
    VMP_END();
}
bool Sha256File(const std::wstring& path, std::string* hexOut) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    bool ok = BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) &&
              BCRYPT_SUCCESS(BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0));
    std::vector<unsigned char> buf(1 << 20);
    DWORD read = 0;
    while (ok && ReadFile(f, buf.data(), (DWORD)buf.size(), &read, nullptr) && read > 0) {
        ok = BCRYPT_SUCCESS(BCryptHashData(h, buf.data(), read, 0));
    }
    unsigned char digest[32] = {};
    if (ok) ok = BCRYPT_SUCCESS(BCryptFinishHash(h, digest, sizeof(digest), 0));
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    CloseHandle(f);
    if (ok) *hexOut = Hex(digest, sizeof(digest));
    return ok;
}

std::string RandomHex(size_t bytes) {
    std::vector<unsigned char> buf(bytes);
    BCryptGenRandom(nullptr, buf.data(), (ULONG)buf.size(), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    return Hex(buf.data(), buf.size());
}

// ---------------------------------------------------------------- http -----

struct HttpResult {
    bool ok = false;
    DWORD status = 0;
    std::string body;
    std::string error;
};

HttpResult HttpCall(const Config& cfg, const std::wstring& verb, const std::string& path,
                    const std::string& body, const std::string& session) {
    HttpResult r;
    std::wstring base = Widen(cfg.server);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    wchar_t basePath[1024] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 255;
    uc.lpszUrlPath = basePath;
    uc.dwUrlPathLength = 1023;
    if (!WinHttpCrackUrl(base.c_str(), 0, 0, &uc)) {
        r.error = "bad_server";
        return r;
    }
    const bool https = uc.nScheme == INTERNET_SCHEME_HTTPS;
    if (!https) { r.error = "https_required"; return r; }
    const bool pinned = !cfg.pin.empty();
    if (pinned) {
        const auto p = pinned_http::Call(cfg.server, Narrow(verb), path, cfg.pin, session, "", "", body);
        r.ok = p.ok; r.status = p.status; r.body = p.body; r.error = p.error; return r;
    }
    std::wstring fullPath = std::wstring(basePath, uc.dwUrlPathLength) + Widen(path);

    HINTERNET hs = WinHttpOpen(L"ApotheosisLauncher/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hs) {
        r.error = "winhttp_open";
        return r;
    }
    WinHttpSetTimeouts(hs, 10000, 10000, 15000, 15000);
    HINTERNET hc = WinHttpConnect(hs, std::wstring(host, uc.dwHostNameLength).c_str(), uc.nPort, 0);
    HINTERNET hr = hc ? WinHttpOpenRequest(hc, verb.c_str(), fullPath.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           https ? WINHTTP_FLAG_SECURE : 0)
                      : nullptr;
    if (!hr) {
        r.error = "winhttp_request";
        if (hc) WinHttpCloseHandle(hc);
        WinHttpCloseHandle(hs);
        return r;
    }
    DWORD disableRedirects = WINHTTP_DISABLE_REDIRECTS;
    if (!WinHttpSetOption(hr, WINHTTP_OPTION_DISABLE_FEATURE, &disableRedirects, sizeof(disableRedirects))) {
        r.error = "redirect_control_failed"; WinHttpCloseHandle(hr); WinHttpCloseHandle(hc); WinHttpCloseHandle(hs); return r;
    }
    if (!session.empty()) {
        std::wstring header = L"X-Session: " + Widen(session) + L"\r\n";
        WinHttpAddRequestHeaders(hr, header.c_str(), (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
    }
    if (!body.empty()) {
        WinHttpAddRequestHeaders(hr, L"Content-Type: application/json\r\n", (DWORD)-1,
                                 WINHTTP_ADDREQ_FLAG_ADD);
    }
    // Certificate chain and hostname must be validated by Windows before any credentials are sent.
    BOOL sent = WinHttpSendRequest(hr, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                   body.empty() ? nullptr : const_cast<char*>(body.data()),
                                   (DWORD)body.size(), (DWORD)body.size(), 0);
    if (sent && WinHttpReceiveResponse(hr, nullptr)) {
        DWORD status = 0;
        DWORD len = sizeof(status);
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
        if (!r.ok) r.error = "http_" + std::to_string(status);
    } else {
        r.error = "send_failed";
    }
    WinHttpCloseHandle(hr);
    if (hc) WinHttpCloseHandle(hc);
    WinHttpCloseHandle(hs);
    return r;
}

// 信封：body 用原始切片参与签名，避免重新序列化导致签名不一致。
std::string MakeEnvelope(const std::string& secret, const std::string& body, std::string* sigOut) {
    const long long ts = (long long)time(nullptr);
    const std::string nonce = RandomHex(16);
    const std::string material = "v1." + std::to_string(ts) + "." + nonce + "." + body;
    std::string sig;
    Hmac(secret, material, &sig);
    if (sigOut) *sigOut = sig;
    return "{\"v\":1,\"ts\":" + std::to_string(ts) + ",\"nonce\":\"" + nonce + "\",\"body\":" + body +
           ",\"sig\":\"" + sig + "\"}";
}

// 从信封里切出 body 原文并验签。
bool OpenEnvelope(const std::string& secret, const std::string& response, std::string* bodyOut,
                  std::string* error) {
    const std::string marker = "\"body\":";
    size_t pos = response.find(marker);
    if (pos == std::string::npos) {
        if (error) *error = "bad_envelope";
        return false;
    }
    size_t start = pos + marker.size();
    while (start < response.size() && isspace((unsigned char)response[start])) ++start;
    int depth = 0;
    bool inStr = false;
    size_t i = start;
    for (; i < response.size(); ++i) {
        const char c = response[i];
        if (inStr) {
            if (c == '\\') { ++i; continue; }
            if (c == '"') inStr = false;
            continue;
        }
        if (c == '"') { inStr = true; continue; }
        if (c == '{' || c == '[') ++depth;
        else if (c == '}' || c == ']') {
            if (--depth == 0) { ++i; break; }
        }
    }
    if (depth != 0) {
        if (error) *error = "unbalanced";
        return false;
    }
    const std::string body = response.substr(start, i - start);

    const Json env = Json::Parse(response);
    const std::string nonce = env["nonce"].str();
    const long long ts = env["ts"].integer();
    const std::string material =
        "v" + std::to_string((int)env["v"].integer(1)) + "." + std::to_string(ts) + "." + nonce + "." + body;
    if (g_pubkey.empty() || nonce.empty() || ts < (long long)time(nullptr) - 120 ||
        ts > (long long)time(nullptr) + 120 ||
        !VerifyResponseSig(g_pubkey, material, env["sig2"].str())) {
        if (error) *error = "bad_signature";
        return false;
    }
    *bodyOut = body;
    return true;
}

std::string JsonEscape(const std::string& s) {
    std::string out;
    for (char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if ((unsigned char)c < 0x20) {
                    char buf[8];
                    _snprintf_s(buf, sizeof(buf), _TRUNCATE, "\\u%04x", c);
                    out += buf;
                } else {
                    out += c;
                }
        }
    }
    return out;
}

std::string ReadIniValue(const std::string& ini, const std::string& key, const std::string& def) {
    const std::string needle = key + "=";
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
    return def;
}

}  // namespace

std::string ComputeHwid() {
    std::string material;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", 0, KEY_QUERY_VALUE, &key) ==
        ERROR_SUCCESS) {
        wchar_t buf[256] = {};
        DWORD cb = sizeof(buf) - sizeof(wchar_t);
        if (RegQueryValueExW(key, L"MachineGuid", nullptr, nullptr, reinterpret_cast<LPBYTE>(buf), &cb) ==
            ERROR_SUCCESS) {
            material += Narrow(buf);
        }
        RegCloseKey(key);
    }
    int regs[4] = {};
    __cpuid(regs, 0);
    char vendor[13] = {};
    memcpy(vendor, &regs[1], 4);
    memcpy(vendor + 4, &regs[3], 4);
    memcpy(vendor + 8, &regs[2], 4);
    material += vendor;
    __cpuid(regs, 1);
    char pid[16] = {};
    _snprintf_s(pid, sizeof(pid), _TRUNCATE, "%08X", (unsigned)regs[0]);
    material += pid;
    wchar_t win[MAX_PATH] = {};
    GetWindowsDirectoryW(win, MAX_PATH);
    DWORD serial = 0;
    GetVolumeInformationW(win, nullptr, 0, &serial, nullptr, nullptr, nullptr, 0);
    char vol[16] = {};
    _snprintf_s(vol, sizeof(vol), _TRUNCATE, "%08X", (unsigned)serial);
    material += vol;

    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    std::string out;
    if (BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0)) &&
        BCRYPT_SUCCESS(BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0))) {
        unsigned char digest[32] = {};
        if (BCRYPT_SUCCESS(BCryptHashData(h, reinterpret_cast<PUCHAR>(material.data()),
                                          (ULONG)material.size(), 0)) &&
            BCRYPT_SUCCESS(BCryptFinishHash(h, digest, sizeof(digest), 0))) {
            out = Hex(digest, sizeof(digest));
        }
    }
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return out;
}

bool LoadConfig(Config* cfg, const std::wstring& path, std::string* error) {
    VMP_BEGIN(Mutation, "cfg_load");
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        // ini 丢了也能跑：用编译期内嵌值生成一份，不再弹「缺少 launcher.ini」
        Config fresh;
        fresh.server = L_VMP_STR(APOTH_SERVER);
        fresh.secret = L_VMP_STR(APOTH_K1);
        fresh.pubkey = L_VMP_STR(APOTH_RESP_PUB);
        fresh.pin = L_VMP_STR(APOTH_PIN);
        fresh.insecureTls = false;
        fresh.buildId = "launcher-2.0";
        fresh.hwid = ComputeHwid();
        if (!fresh.secret.empty() && !fresh.pubkey.empty()) {
            SaveConfig(fresh, path);
            *cfg = fresh;
            g_pubkey = fresh.pubkey;
            return true;
        }
        if (error) *error = "config_missing";
        return false;
    }
    LARGE_INTEGER size{};
    GetFileSizeEx(f, &size);
    std::string ini((size_t)size.QuadPart, '\0');
    DWORD read = 0;
    ReadFile(f, ini.data(), (DWORD)ini.size(), &read, nullptr);
    ini.resize(read);
    CloseHandle(f);

    cfg->server = L_VMP_STR(APOTH_SERVER);
    cfg->secret = L_VMP_STR(APOTH_K1);
    cfg->k3 = ReadIniValue(ini, "secret_k3", "");
    cfg->pubkey = L_VMP_STR(APOTH_RESP_PUB);
    cfg->pin = L_VMP_STR(APOTH_PIN);
    cfg->hwid.clear();
    cfg->buildId = ReadIniValue(ini, "build", "launcher-2.0");
    cfg->insecureTls = false;
    if (cfg->hwid.empty()) cfg->hwid = ComputeHwid();
    g_pubkey = cfg->pubkey;
    if (cfg->secret.empty() || cfg->pubkey.empty()) {
        if (error) *error = "secret_missing";
        return false;
    }
    return true;
    VMP_END();
}

bool SaveConfig(const Config& cfg, const std::wstring& path) {
    std::string ini;
    ini += "server=" + cfg.server + "\r\n";
    ini += "hwid=" + cfg.hwid + "\r\n";
    ini += "build=" + cfg.buildId + "\r\n";
    ini += std::string("insecure=") + (cfg.insecureTls ? "1" : "0") + "\r\n";
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    WriteFile(f, ini.data(), (DWORD)ini.size(), &written, nullptr);
    CloseHandle(f);
    return true;
}

bool Login(const Config& cfg, const std::string& user, const std::string& pass,
           std::string* session, std::vector<VersionItem>* versions, std::string* error) {
    VMP_ULTRA("login");
    const bool ok = LoginInner(cfg, user, pass, session, versions, error);
    VMP_END();
    return ok;
}

bool IsTransientNetworkError(const std::string& err) {
    return err.empty() || err == "no_response" || err == "recv_timeout" || err == "recv_failed" ||
           err == "tls_handshake_eof" || err == "tls_handshake_timeout" || err == "tls_send_failed" ||
           err == "connect_failed" || err == "bad_http_response" || err == "truncated_body" ||
           err == "send_failed" || err == "stream_read_failed";
}

bool LoginInner(const Config& cfg, const std::string& user, const std::string& pass,
                std::string* session, std::vector<VersionItem>* versions, std::string* error) {
    g_pubkey = cfg.pubkey;
    const std::string body = "{\"username\":\"" + JsonEscape(user) + "\",\"password\":\"" +
                             JsonEscape(pass) + "\",\"hwid\":\"" + cfg.hwid +
                             "\",\"client_version\":\"" + cfg.buildId + "\",\"build\":\"" + cfg.buildId + "\"}";
    std::string envelope;
    HttpResult r;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (attempt > 0) Sleep(400);
        envelope = MakeEnvelope(cfg.secret, body, nullptr);
        r = HttpCall(cfg, L"POST", "/v1/auth/login", envelope, "");
        if (!r.body.empty()) break;
        if (!IsTransientNetworkError(r.error)) break;
    }
    if (r.body.empty()) {
        if (error) *error = r.error.empty() ? "no_response" : r.error;
        return false;
    }
    std::string inner;
    std::string envErr;
    if (!OpenEnvelope(cfg.secret, r.body, &inner, &envErr)) {
        if (error) *error = envErr;
        return false;
    }
    const Json payload = Json::Parse(inner);
    if (!payload["ok"].boolean()) {
        if (error) *error = payload["code"].str("AUTH_FAILED");
        return false;
    }
    if (payload["request_nonce"].str() != Json::Parse(envelope)["nonce"].str()) { if (error) *error = "response_mismatch"; return false; }
    *session = payload["session"].str();
    if (versions) {
        versions->clear();
        for (const Json& v : payload["versions"].items()) {
            VersionItem item;
            item.version = v["version"].str();
            item.channel = v["channel"].str();
            item.sha256 = v["sha256"].str();
            item.download = v["download"].str();
            item.notes = v["notes"].str();
            item.reason = v["reason"].str();
            item.size = v["size"].integer();
            item.selectable = v["selectable"].boolean();
            item.forced = v["force"].boolean();
            versions->push_back(item);
        }
    }
    return true;
}

bool SelectVersion(const Config& cfg, const std::string& session, const std::string& version,
                   VersionItem* picked, std::string* error) {
    g_pubkey = cfg.pubkey;
    const std::string body = "{\"version\":\"" + JsonEscape(version) + "\"}";
    std::string envelope;
    HttpResult r;
    for (int attempt = 0; attempt < 2; ++attempt) {
        if (attempt > 0) Sleep(400);
        envelope = MakeEnvelope(cfg.secret, body, nullptr);
        r = HttpCall(cfg, L"POST", "/v1/version/select", envelope, session);
        if (!r.body.empty()) break;
        if (!IsTransientNetworkError(r.error)) break;
    }
    std::string inner;
    std::string envErr;
    if (r.body.empty() || !OpenEnvelope(cfg.secret, r.body, &inner, &envErr)) {
        if (error) *error = r.error.empty() ? envErr : r.error;
        return false;
    }
    const Json payload = Json::Parse(inner);
    if (!payload["ok"].boolean()) {
        if (error) *error = payload["code"].str("VERSION_DENIED");
        return false;
    }
    if (payload["request_nonce"].str() != Json::Parse(envelope)["nonce"].str()) { if (error) *error = "response_mismatch"; return false; }
    picked->version = payload["version"].str();
    picked->sha256 = payload["sha256"].str();
    picked->size = payload["size"].integer();
    picked->download = payload["download"].str();
    return true;
}

namespace {

bool StreamGetWinHttp(const Config& cfg, const std::string& path, const std::string& session,
                      unsigned long long rangeStart, unsigned long timeoutMs,
                      pinned_http::StreamCallback cb, void* ctx,
                      unsigned long* statusOut, std::string* errorOut) {
    std::wstring base = Widen(cfg.server);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    wchar_t basePath[1024] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 255;
    uc.lpszUrlPath = basePath;
    uc.dwUrlPathLength = 1023;
    if (!WinHttpCrackUrl(base.c_str(), 0, 0, &uc) || uc.nScheme != INTERNET_SCHEME_HTTPS) {
        if (errorOut) *errorOut = "https_required";
        return false;
    }
    std::wstring fullPath = std::wstring(basePath, uc.dwUrlPathLength) + Widen(path);
    HINTERNET hs = WinHttpOpen(L"ApotheosisLauncher/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hs) { if (errorOut) *errorOut = "winhttp_open"; return false; }
    WinHttpSetTimeouts(hs, 10000, 10000, (int)timeoutMs, (int)timeoutMs);
    HINTERNET hc = WinHttpConnect(hs, std::wstring(host, uc.dwHostNameLength).c_str(), uc.nPort, 0);
    HINTERNET hr = hc ? WinHttpOpenRequest(hc, L"GET", fullPath.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           WINHTTP_FLAG_SECURE) : nullptr;
    if (!hr) {
        if (errorOut) *errorOut = "winhttp_request";
        if (hc) WinHttpCloseHandle(hc);
        WinHttpCloseHandle(hs);
        return false;
    }
    DWORD disableRedirects = WINHTTP_DISABLE_REDIRECTS;
    WinHttpSetOption(hr, WINHTTP_OPTION_DISABLE_FEATURE, &disableRedirects, sizeof(disableRedirects));
    if (!session.empty()) {
        std::wstring header = L"X-Session: " + Widen(session) + L"\r\n";
        WinHttpAddRequestHeaders(hr, header.c_str(), (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
    }
    if (rangeStart > 0) {
        std::wstring rh = L"Range: bytes=" + std::to_wstring(rangeStart) + L"-\r\n";
        WinHttpAddRequestHeaders(hr, rh.c_str(), (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
    }
    bool ok = false;
    if (WinHttpSendRequest(hr, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr, 0, 0, 0) &&
        WinHttpReceiveResponse(hr, nullptr)) {
        DWORD status = 0;
        DWORD len = sizeof(status);
        WinHttpQueryHeaders(hr, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &len, WINHTTP_NO_HEADER_INDEX);
        if (statusOut) *statusOut = status;
        unsigned long long contentLen = 0;
        bool hasContentLen = false;
        wchar_t clBuf[64] = {};
        DWORD clLen = sizeof(clBuf);
        if (WinHttpQueryHeaders(hr, WINHTTP_QUERY_CONTENT_LENGTH, WINHTTP_HEADER_NAME_BY_INDEX,
                                clBuf, &clLen, WINHTTP_NO_HEADER_INDEX)) {
            contentLen = _wcstoui64(clBuf, nullptr, 10);
            hasContentLen = true;
        }
        if (status == 200 || status == 206) {
            std::vector<char> buf(65536);
            unsigned long long received = 0;
            bool readErr = false;
            bool aborted = false;
            for (;;) {
                DWORD got = 0;
                if (!WinHttpReadData(hr, buf.data(), (DWORD)buf.size(), &got)) {
                    readErr = true;
                    break;
                }
                if (got == 0) break;
                received += got;
                if (cb && !cb(status, buf.data(), got, received, contentLen, ctx)) {
                    aborted = true;
                    break;
                }
            }
            if (aborted) {
                if (errorOut) *errorOut = "write_aborted";
            } else if (readErr) {
                if (errorOut) *errorOut = "recv_failed";
            } else if (hasContentLen && received < contentLen) {
                if (errorOut) *errorOut = "truncated_body";
            } else {
                ok = true;
            }
        } else {
            if (errorOut) *errorOut = "http_" + std::to_string(status);
        }
    } else {
        if (errorOut) *errorOut = "send_failed";
    }
    WinHttpCloseHandle(hr);
    WinHttpCloseHandle(hc);
    WinHttpCloseHandle(hs);
    return ok;
}

unsigned long long FileSizeOrZero(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return 0;
    ULARGE_INTEGER sz{};
    sz.LowPart = fad.nFileSizeLow;
    sz.HighPart = fad.nFileSizeHigh;
    return sz.QuadPart;
}

}  // namespace

bool DownloadBuildEx(const Config& cfg, const std::string& session, const VersionItem& item,
                     const std::wstring& dst, std::string* error,
                     void (*progress)(const DownloadProgress&, void*), void* ctx) {
    // 若目标文件已存在且校验和一致，直接复用，避免重复下载。
    if (item.sha256.size() == 64 && FileSizeOrZero(dst) > 0) {
        std::string existingHash;
        if (Sha256File(dst, &existingHash) && existingHash == item.sha256) {
            if (progress) {
                DownloadProgress p;
                p.percent = 100;
                p.downloaded = item.size > 0 ? (unsigned long long)item.size : FileSizeOrZero(dst);
                p.total = p.downloaded;
                progress(p, ctx);
            }
            return true;
        }
    }

    const std::wstring partPath = dst + L".part";
    unsigned long long expectedTotal = item.size > 0 ? (unsigned long long)item.size : 0;
    unsigned long long existing = FileSizeOrZero(partPath);
    if (expectedTotal > 0 && existing > expectedTotal) {
        DeleteFileW(partPath.c_str());
        existing = 0;
    }

    struct StreamState {
        HANDLE file = INVALID_HANDLE_VALUE;
        unsigned long long baseOffset = 0;
        unsigned long long expectedTotal = 0;
        unsigned long long attemptBytes = 0;
        unsigned long long startTick = 0;
        unsigned long long lastReportTick = 0;
        int lastReportPct = -1;
        int attempt = 1;
        bool firstChunk = true;
        bool writeFailed = false;
        void (*progress)(const DownloadProgress&, void*) = nullptr;
        void* ctx = nullptr;
    };

    auto onChunk = [](unsigned long status, const char* data, size_t len,
                      unsigned long long received, unsigned long long respTotal, void* rawCtx) -> bool {
        auto* st = static_cast<StreamState*>(rawCtx);
        if (st->firstChunk) {
            st->firstChunk = false;
            if (status == 200 && st->baseOffset > 0) {
                // 服务端未接受 Range，从 0 重新写
                LARGE_INTEGER zero{};
                SetFilePointerEx(st->file, zero, nullptr, FILE_BEGIN);
                SetEndOfFile(st->file);
                st->baseOffset = 0;
            }
            if (st->expectedTotal == 0 && respTotal > 0) {
                st->expectedTotal = (status == 206) ? (st->baseOffset + respTotal) : respTotal;
            }
        }
        size_t off = 0;
        while (off < len) {
            DWORD w = 0;
            if (!WriteFile(st->file, data + off, (DWORD)(len - off), &w, nullptr) || w == 0) {
                st->writeFailed = true;
                return false;
            }
            off += w;
        }
        st->attemptBytes = received;
        const unsigned long long downloaded = st->baseOffset + received;
        const unsigned long long nowTick = GetTickCount64();
        int pct = 1;
        if (st->expectedTotal > 0) {
            pct = (int)((downloaded * 99ULL) / st->expectedTotal);
            if (pct < 1) pct = 1;
            if (pct > 99) pct = 99;
        }
        if (st->progress && (nowTick - st->lastReportTick >= 150 || pct != st->lastReportPct)) {
            st->lastReportTick = nowTick;
            st->lastReportPct = pct;
            DownloadProgress p;
            p.percent = pct;
            p.downloaded = downloaded;
            p.total = st->expectedTotal;
            const double elapsedSec = (double)(nowTick - st->startTick) / 1000.0;
            if (elapsedSec > 0.05) p.bytesPerSec = (double)st->attemptBytes / elapsedSec;
            p.attempt = st->attempt;
            st->progress(p, st->ctx);
        }
        return true;
    };

    constexpr int kMaxAttempts = 6;
    std::string lastErr;
    bool downloadedOk = false;

    for (int attempt = 1; attempt <= kMaxAttempts; ++attempt) {
        if (attempt > 1) {
            Sleep((DWORD)(std::min)(attempt * 1000, 4000));
            existing = FileSizeOrZero(partPath);
            if (expectedTotal > 0 && existing > expectedTotal) {
                DeleteFileW(partPath.c_str());
                existing = 0;
            }
        }

        if (expectedTotal > 0 && existing == expectedTotal) {
            downloadedOk = true;
            break;
        }

        HANDLE f = CreateFileW(partPath.c_str(), GENERIC_WRITE, 0, nullptr,
                               existing > 0 ? OPEN_ALWAYS : CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) {
            if (error) *error = "write_failed";
            return false;
        }
        if (existing > 0) {
            LARGE_INTEGER pos{};
            pos.QuadPart = (LONGLONG)existing;
            SetFilePointerEx(f, pos, nullptr, FILE_BEGIN);
        }

        StreamState st;
        st.file = f;
        st.baseOffset = existing;
        st.expectedTotal = expectedTotal;
        st.startTick = GetTickCount64();
        st.lastReportTick = 0;
        st.attempt = attempt;
        st.progress = progress;
        st.ctx = ctx;

        if (progress) {
            DownloadProgress p;
            p.percent = expectedTotal > 0 ? (int)((std::max)(1ULL, (existing * 99ULL) / expectedTotal)) : 1;
            p.downloaded = existing;
            p.total = expectedTotal;
            p.attempt = attempt;
            progress(p, ctx);
        }

        unsigned long status = 0;
        std::string reqErr;
        bool ok = false;
        if (!cfg.pin.empty()) {
            const auto sr = pinned_http::StreamGet(cfg.server, item.download, cfg.pin, session,
                                                   existing, 30000, onChunk, &st);
            ok = sr.ok;
            status = sr.status;
            reqErr = sr.error;
        } else {
            ok = StreamGetWinHttp(cfg, item.download, session, existing, 30000,
                                  onChunk, &st, &status, &reqErr);
        }
        CloseHandle(f);

        if (st.writeFailed) {
            if (error) *error = "write_failed";
            return false;
        }
        if (ok) {
            downloadedOk = true;
            break;
        }
        lastErr = reqErr.empty() ? "download_failed" : reqErr;
        if (status == 416) {
            DeleteFileW(partPath.c_str());
            existing = 0;
            continue;
        }
        if (!IsTransientNetworkError(lastErr)) {
            if (error) *error = lastErr;
            return false;
        }
    }

    if (!downloadedOk) {
        if (error) *error = lastErr.empty() ? "download_failed" : lastErr;
        return false;
    }

    if (progress) {
        DownloadProgress p;
        p.percent = 99;
        p.downloaded = expectedTotal ? expectedTotal : FileSizeOrZero(partPath);
        p.total = p.downloaded;
        p.verifying = true;
        progress(p, ctx);
    }

    std::string actual;
    if (!Sha256File(partPath, &actual)) {
        if (error) *error = "hash_failed";
        return false;
    }
    if (item.sha256.size() != 64 || actual != item.sha256) {
        DeleteFileW(partPath.c_str());
        if (error) *error = "hash_mismatch";
        return false;
    }
    if (!MoveFileExW(partPath.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        if (error) *error = "write_failed";
        return false;
    }
    if (progress) {
        DownloadProgress p;
        p.percent = 100;
        p.downloaded = expectedTotal ? expectedTotal : FileSizeOrZero(dst);
        p.total = p.downloaded;
        progress(p, ctx);
    }
    return true;
}

bool DownloadBuild(const Config& cfg, const std::string& session, const VersionItem& item,
                   const std::wstring& dst, std::string* error,
                   void (*progress)(int, void*), void* ctx) {
    struct Adapter {
        void (*fn)(int, void*);
        void* ctx;
    } adapter{progress, ctx};
    return DownloadBuildEx(
        cfg, session, item, dst, error,
        [](const DownloadProgress& p, void* raw) {
            auto* a = static_cast<Adapter*>(raw);
            if (a->fn) a->fn(p.percent, a->ctx);
        },
        &adapter);
}

bool ReportTelemetry(const Config& cfg, const std::string& session, const std::string& event,
                     int severity, const std::string& bitsJson, std::string* error) {
    g_pubkey = cfg.pubkey;
    const std::string body = "{\"event\":\"" + JsonEscape(event) + "\",\"severity\":" +
                             std::to_string(severity) + ",\"bits\":" + bitsJson +
                             ",\"build\":\"" + cfg.buildId + "\"}";
    const std::string envelope = MakeEnvelope(cfg.secret, body, nullptr);
    HttpResult r = HttpCall(cfg, L"POST", "/v1/telemetry", envelope, session);
    if (!r.ok) {
        if (error) *error = r.error;
        return false;
    }
    return true;
}

bool FetchModelKey(const Config& cfg, const std::string& session, const std::string& modelId,
                   std::string* wrappedKey, std::string* err) {
    g_pubkey = cfg.pubkey;
    const std::string body = "{\"model_id\":\"" + JsonEscape(modelId) + "\"}";
    const std::string envelope = MakeEnvelope(cfg.secret, body, nullptr);
    HttpResult r = HttpCall(cfg, L"POST", "/v1/model/key", envelope, session);
    std::string inner;
    std::string envErr;
    if (r.body.empty() || !OpenEnvelope(cfg.secret, r.body, &inner, &envErr)) {
        if (err) *err = r.error.empty() ? envErr : r.error;
        return false;
    }
    const Json payload = Json::Parse(inner);
    if (!payload["ok"].boolean()) {
        if (err) *err = payload["code"].str("MODEL_NOT_LICENSED");
        return false;
    }
    if (payload["request_nonce"].str() != Json::Parse(envelope)["nonce"].str()) { if (err) *err = "response_mismatch"; return false; }
    *wrappedKey = payload["key"].str();
    return true;
}

bool FetchModelBlob(const Config& cfg, const std::string& session, const std::string& modelId,
                    const std::wstring& dst, std::string* err) {
    HttpResult r = HttpCall(cfg, L"GET", "/v1/model/blob?id=" + modelId, "", session);
    if (!r.ok || r.body.empty()) {
        if (err) *err = r.error;
        return false;
    }
    HANDLE f = CreateFileW(dst.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        if (err) *err = "write_failed";
        return false;
    }
    DWORD w = 0;
    WriteFile(f, r.body.data(), (DWORD)r.body.size(), &w, nullptr);
    CloseHandle(f);
    return true;
}

bool FetchModels(const Config& cfg, const std::string& session, std::vector<ModelItem>* out,
                 std::string* error) {
    g_pubkey = cfg.pubkey;
    const std::string envelope = MakeEnvelope(cfg.secret, "{}", nullptr);
    HttpResult r = HttpCall(cfg, L"POST", "/v1/model/list", envelope, session);
    std::string inner;
    std::string envErr;
    if (r.body.empty() || !OpenEnvelope(cfg.secret, r.body, &inner, &envErr)) {
        if (error) *error = r.error.empty() ? envErr : r.error;
        return false;
    }
    const Json payload = Json::Parse(inner);
    if (!payload["ok"].boolean()) {
        if (error) *error = payload["code"].str("MODEL_LIST_FAILED");
        return false;
    }
    if (payload["request_nonce"].str() != Json::Parse(envelope)["nonce"].str()) { if (error) *error = "response_mismatch"; return false; }
    for (const Json& m : payload["models"].items()) {
        ModelItem item;
        item.id = m["id"].str();
        item.name = m["name"].str();
        item.version = m["version"].str();
        item.entitled = m["entitled"].boolean();
        out->push_back(item);
    }
    return true;
}

}  // namespace api
