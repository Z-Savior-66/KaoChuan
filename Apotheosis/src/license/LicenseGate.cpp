#include "LicenseGate.h"
#include "heartbeat_policy.h"
#ifdef BH_WITH_VMP
#include "VMProtectSDK.h"
#pragma comment(lib, "VMProtectSDK64.lib")
#define VMP_BEGIN(k, n) VMProtectBegin##k(n)
#define VMP_END() VMProtectEnd()
#else
#define VMP_BEGIN(k, n) ((void)0)
#define VMP_END() ((void)0)
#endif
#include "../../../shared/pinnedtls/pinned_http.h"
#include "../../../shared/security/env_probe.h"

#include <windows.h>
#include <shlobj.h>
#include <intrin.h>
#include <bcrypt.h>
#include <winhttp.h>
#include <wincrypt.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cwctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")

#ifndef APOTH_PIN
#define APOTH_PIN ""
#endif
#ifndef APOTH_RESP_PUB
#define APOTH_RESP_PUB ""
#endif
#ifndef APOTH_K1
#define APOTH_K1 ""
#endif
#ifndef APOTH_SERVER
#define APOTH_SERVER "https://43.142.96.150:8443"
#endif

namespace license {
namespace {

namespace fs = std::filesystem;

#ifdef BH_WITH_VMP
struct VmpStrA {
    const char* p = nullptr;
    explicit VmpStrA(const char* raw) : p(VMProtectDecryptStringA(raw)) {}
    ~VmpStrA() { if (p) VMProtectFreeString(p); }
    std::string str() const { return p ? std::string(p) : std::string(); }
    VmpStrA(const VmpStrA&) = delete;
    VmpStrA& operator=(const VmpStrA&) = delete;
};
struct VmpStrW {
    const wchar_t* p = nullptr;
    explicit VmpStrW(const wchar_t* raw) : p(VMProtectDecryptStringW(raw)) {}
    ~VmpStrW() { if (p) VMProtectFreeString(p); }
    std::wstring str() const { return p ? std::wstring(p) : std::wstring(); }
    VmpStrW(const VmpStrW&) = delete;
    VmpStrW& operator=(const VmpStrW&) = delete;
};
#define VMP_STR_A(s) (VmpStrA(s).str())
#define VMP_STR_W(s) (VmpStrW(s).str())
#else
#define VMP_STR_A(s) std::string(s)
#define VMP_STR_W(s) std::wstring(s)
#endif

#ifdef APOTH_LOCAL_TEST
constexpr bool kLocalTestBuild = true;
#else
constexpr bool kLocalTestBuild = false;
#endif

struct GateConfig {
    std::string server = "https://43.142.96.150:8443";
    std::string secret;   // app_secret_k1
    std::string session;
    std::string hwid;
    int offlineGrace = 1800;
    std::string pubkey;   // 响应验签公钥（ECDSA P-256，公开）
    std::string pin;      // 服务端证书指纹 sha256(cert DER)；填了就只认这一张
    bool insecure = false;
    bool loaded = false;
};

GateConfig g_cfg;

// ------------------------------------------------ 运行期加密保险库 & 反调试 --

constexpr uint64_t kVaultSealedMagic = 0x7E4B91C2A83D5F19ULL;
constexpr uint64_t kVaultMacDomain   = 0xD6E8FEB86659FD93ULL;
constexpr uint64_t kFastGateSalt     = 0x4F1BBCDC5A7E9135ULL;
constexpr uint32_t kDegradeAim       = 0x1u;
constexpr uint32_t kDegradeTrigger   = 0x2u;
constexpr uint32_t kDegradeAll       = 0x3u;
constexpr uint64_t kLeaseWindowMs    =
    static_cast<uint64_t>(HeartbeatPolicy::intervalMs) * HeartbeatPolicy::failureLimit + 180000ULL;

inline uint64_t Rotl64(uint64_t v, int r) {
    return (v << r) | (v >> (64 - r));
}

inline uint64_t Mix64(uint64_t x) {
    x ^= x >> 30;
    x *= 0xBF58476D1CE4E5B9ULL;
    x ^= x >> 27;
    x *= 0x94D049BB133111EBULL;
    x ^= x >> 31;
    return x;
}

uint64_t Fnv1a64(const std::string& s) {
    uint64_t h = 0xCBF29CE484222325ULL;
    for (unsigned char c : s) {
        h ^= c;
        h *= 0x100000001B3ULL;
    }
    return h;
}

uint64_t ComputeVaultMac(uint64_t encState, uint64_t encLease, uint64_t encSession,
                         uint64_t encEpoch, uint64_t k0, uint64_t k1) {
    uint64_t h = kVaultMacDomain ^ Mix64(k0);
    h = Mix64(h ^ encState ^ Rotl64(k1, 13));
    h = Mix64(h ^ encLease ^ Rotl64(k0, 29));
    h = Mix64(h ^ encSession ^ Rotl64(k1, 41));
    h = Mix64(h ^ encEpoch ^ (k0 + k1));
    return h;
}

uint64_t RandomU64() {
    uint64_t v = 0;
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&v), sizeof(v),
                                        BCRYPT_USE_SYSTEM_PREFERRED_RNG)) || v == 0) {
        v = Mix64(GetTickCount64() ^ (static_cast<uint64_t>(GetCurrentProcessId()) << 32) ^
                  static_cast<uint64_t>(GetCurrentThreadId()));
    }
    return v ? v : 0x9E3779B97F4A7C15ULL;
}

struct SessionVault {
    std::mutex mtx;
    uint64_t k0 = 0;
    uint64_t k1 = 0;
    uint64_t encState = 0;
    uint64_t encLeaseDeadline = 0;
    uint64_t encSessionHash = 0;
    uint64_t encEpoch = 0;
    uint64_t mac = 0;
    std::atomic<uint64_t> fastGateToken{0};
    std::atomic<uint64_t> fastGateKey{0};
    std::atomic<uint64_t> lastWatchdogTickMs{0};
    std::atomic<uint32_t> degradeMask{0};
    std::atomic<bool> tamperReported{false};
    std::atomic<uint64_t> poisonDeadlineMs{0};
    std::atomic<bool> watchdogStop{false};
    std::thread watchdogThread;

    ~SessionVault() {
        watchdogStop.store(true, std::memory_order_release);
        if (watchdogThread.joinable()) {
            watchdogThread.join();
        }
    }
};

SessionVault g_vault;

uint32_t ParseDegradeMaskFromInner(const std::string& inner) {
    uint32_t mask = 0;
    size_t pos = 0;
    while ((pos = inner.find("\"kind\":\"degrade\"", pos)) != std::string::npos) {
        const size_t objEnd = inner.find('}', pos);
        const std::string slice = inner.substr(pos, objEnd == std::string::npos ? 256 : (objEnd - pos));
        if (slice.find("\"module\":\"all\"") != std::string::npos) {
            mask |= kDegradeAll;
        }
        if (slice.find("\"module\":\"aim\"") != std::string::npos) {
            mask |= kDegradeAim;
        }
        if (slice.find("\"module\":\"trigger\"") != std::string::npos) {
            mask |= kDegradeTrigger;
        }
        pos += 16;
    }
    return mask;
}

void SealVaultLocked(const std::string& session, const std::string& hwid,
                     const std::string& secret, int ttlSeconds, uint32_t degradeMask = 0) {
    if (g_vault.poisonDeadlineMs.load(std::memory_order_acquire) != 0) return;
    const uint64_t now = GetTickCount64();
    uint64_t windowMs = kLeaseWindowMs;
    if (ttlSeconds >= 600) {
        const uint64_t serverWindow = static_cast<uint64_t>(ttlSeconds) * 1000ULL + 60000ULL;
        windowMs = std::min<uint64_t>(serverWindow, kLeaseWindowMs);
    }
    const uint64_t k0 = RandomU64();
    const uint64_t k1 = RandomU64();
    const uint64_t prevEpoch = (g_vault.k1 != 0) ? (g_vault.encEpoch ^ Rotl64(g_vault.k1, 57)) : 0ULL;
    const uint64_t nextEpoch = prevEpoch + 1ULL;
    const uint64_t sessionHash = Fnv1a64(session + "|" + hwid + "|" + secret);

    g_vault.k0 = k0;
    g_vault.k1 = k1;
    g_vault.encState = kVaultSealedMagic ^ k0;
    g_vault.encLeaseDeadline = (now + windowMs) ^ k1;
    g_vault.encSessionHash = sessionHash ^ (k0 * 0x9E3779B97F4A7C15ULL);
    g_vault.encEpoch = nextEpoch ^ Rotl64(k1, 57);
    g_vault.mac = ComputeVaultMac(g_vault.encState, g_vault.encLeaseDeadline,
                                  g_vault.encSessionHash, g_vault.encEpoch, k0, k1);
    g_vault.degradeMask.store(degradeMask, std::memory_order_release);
    g_vault.fastGateKey.store(k0, std::memory_order_release);
    g_vault.fastGateToken.store(Mix64(k0 ^ kFastGateSalt), std::memory_order_release);
    g_vault.lastWatchdogTickMs.store(now, std::memory_order_release);
}

void ClearVaultLocked() {
    g_vault.k0 = 0;
    g_vault.k1 = 0;
    g_vault.encState = 0;
    g_vault.encLeaseDeadline = 0;
    g_vault.encSessionHash = 0;
    g_vault.encEpoch = 0;
    g_vault.mac = 0;
    g_vault.fastGateKey.store(0, std::memory_order_release);
    g_vault.fastGateToken.store(0, std::memory_order_release);
}

bool ValidateVaultLocked(uint64_t nowMs) {
    if (g_vault.poisonDeadlineMs.load(std::memory_order_acquire) != 0) return false;
    if (g_vault.k0 == 0 || g_vault.k1 == 0) return false;
    const uint64_t expectedMac = ComputeVaultMac(g_vault.encState, g_vault.encLeaseDeadline,
                                                 g_vault.encSessionHash, g_vault.encEpoch,
                                                 g_vault.k0, g_vault.k1);
    if (expectedMac != g_vault.mac) return false;
    if ((g_vault.encState ^ g_vault.k0) != kVaultSealedMagic) return false;
    const uint64_t deadline = g_vault.encLeaseDeadline ^ g_vault.k1;
    if (deadline == 0 || nowMs > deadline) return false;
    const uint64_t epoch = g_vault.encEpoch ^ Rotl64(g_vault.k1, 57);
    if (epoch == 0) return false;
    const uint64_t expectedHash = Fnv1a64(g_cfg.session + "|" + g_cfg.hwid + "|" + g_cfg.secret);
    if ((g_vault.encSessionHash ^ (g_vault.k0 * 0x9E3779B97F4A7C15ULL)) != expectedHash) return false;
    return true;
}

void PoisonVaultAndScheduleAbort(bool immediate = false) {
    {
        std::lock_guard<std::mutex> lock(g_vault.mtx);
        ClearVaultLocked();
    }
    const uint64_t now = GetTickCount64();
    if (immediate) {
        g_vault.poisonDeadlineMs.store(now, std::memory_order_release);
        TerminateProcess(GetCurrentProcess(), 0xC0000409u);
        return;
    }
    uint64_t expected = 0;
    const uint64_t delayMs = 1200ULL + (RandomU64() % 2200ULL);
    g_vault.poisonDeadlineMs.compare_exchange_strong(expected, now + delayMs,
                                                     std::memory_order_acq_rel);
}

void CheckPendingPoisonAbort() {
    const uint64_t deadline = g_vault.poisonDeadlineMs.load(std::memory_order_acquire);
    if (deadline != 0 && GetTickCount64() >= deadline) {
        TerminateProcess(GetCurrentProcess(), 0xC0000409u);
    }
}

bool CheckImageIntegrity() {
#ifdef BH_WITH_VMP
    if (!VMProtectIsValidImageCRC()) return false;
#endif
    return true;
}

bool CheckDebuggerDynamic() {
#ifdef BH_WITH_VMP
    if (VMProtectIsDebuggerPresent(false)) return true;
#endif
    return security::ProbeDebugEnvironment().anyActiveDebugger();
}

void HideCurrentThreadFromDebugger() {
    using NtSetInformationThreadFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG);
    static const auto pNtSetInfoThread = reinterpret_cast<NtSetInformationThreadFn>(
        GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtSetInformationThread"));
    if (pNtSetInfoThread) {
        pNtSetInfoThread(GetCurrentThread(), 0x11 /*ThreadHideFromDebugger*/, nullptr, 0);
    }
}

__declspec(noinline) bool WatchdogStep() {
    VMP_BEGIN(Ultra, "runtime_watchdog");
    if (kLocalTestBuild) return true;
    CheckPendingPoisonAbort();
    if (!CheckImageIntegrity() || CheckDebuggerDynamic()) {
        PoisonVaultAndScheduleAbort(false);
        return false;
    }
    bool valid = false;
    {
        std::lock_guard<std::mutex> lock(g_vault.mtx);
        valid = ValidateVaultLocked(GetTickCount64());
    }
    if (!valid) {
        PoisonVaultAndScheduleAbort(false);
        return false;
    }
    g_vault.lastWatchdogTickMs.store(GetTickCount64(), std::memory_order_release);
    return true;
    VMP_END();
}

void StartRuntimeWatchdog() {
    if (kLocalTestBuild) return;
    std::lock_guard<std::mutex> lock(g_vault.mtx);
    if (g_vault.watchdogThread.joinable()) return;
    g_vault.watchdogStop.store(false, std::memory_order_release);
    g_vault.lastWatchdogTickMs.store(GetTickCount64(), std::memory_order_release);
    g_vault.watchdogThread = std::thread([] {
        HideCurrentThreadFromDebugger();
        while (!g_vault.watchdogStop.load(std::memory_order_acquire)) {
            const uint64_t sleepMs = 3500ULL + (RandomU64() % 2000ULL);
            for (uint64_t elapsed = 0; elapsed < sleepMs; elapsed += 100ULL) {
                if (g_vault.watchdogStop.load(std::memory_order_acquire)) return;
                CheckPendingPoisonAbort();
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            WatchdogStep();
        }
    });
}

// --------------------------------------------------------------- 基础工具 --

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring Widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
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

fs::path ExeDir() {
    wchar_t buf[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
    return fs::path(buf).parent_path();
}

fs::path DataDir() {
    wchar_t* base = nullptr;
    std::wstring root;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &base)) && base) {
        root = base;
        CoTaskMemFree(base);
    } else {
        wchar_t buf[MAX_PATH] = {};
        GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
        root = buf;
    }
    const fs::path dir = fs::path(root) / L"Apotheosis";
    std::error_code ec;
    fs::create_directories(dir, ec);
    return dir;
}

// ------------------------------------------------------------- HMAC / HKDF --

bool Hmac(const std::string& key, const std::string& data, std::vector<unsigned char>* out) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr,
                                                    BCRYPT_ALG_HANDLE_HMAC_FLAG))) {
        return false;
    }
    BCRYPT_HASH_HANDLE h = nullptr;
    bool ok = BCRYPT_SUCCESS(BCryptCreateHash(alg, &h, nullptr, 0,
                                              reinterpret_cast<PUCHAR>(const_cast<char*>(key.data())),
                                              (ULONG)key.size(), 0));
    out->assign(32, 0);
    if (ok) {
        ok = BCRYPT_SUCCESS(BCryptHashData(h, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())),
                                           (ULONG)data.size(), 0)) &&
             BCRYPT_SUCCESS(BCryptFinishHash(h, out->data(), 32, 0));
    }
    if (h) BCryptDestroyHash(h);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

std::string HmacHex(const std::string& key, const std::string& data) {
    std::vector<unsigned char> mac;
    if (!Hmac(key, data, &mac)) return {};
    return Hex(mac.data(), mac.size());
}

// HKDF-SHA256（与 Go 侧 hkdfSHA256 完全一致：HMAC(salt, secret) → expand(info||i)）
std::string HkdfSha256(const std::string& secret, const std::string& salt, const std::string& info,
                       size_t length) {
    std::vector<unsigned char> prk;
    if (!Hmac(salt, secret, &prk)) return {};
    std::string prkStr(reinterpret_cast<char*>(prk.data()), prk.size());
    std::string out;
    std::string prev;
    for (unsigned char i = 1; out.size() < length; ++i) {
        std::string block = prev + info;
        block.push_back(static_cast<char>(i));
        std::vector<unsigned char> t;
        if (!Hmac(prkStr, block, &t)) return {};
        prev.assign(reinterpret_cast<char*>(t.data()), t.size());
        out += prev;
    }
    out.resize(length);
    return out;
}

std::string Base64UrlDecode(const std::string& in) {
    static const std::string kAlphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    int table[256];
    for (int i = 0; i < 256; ++i) table[i] = -1;
    for (size_t i = 0; i < kAlphabet.size(); ++i) table[(unsigned char)kAlphabet[i]] = (int)i;
    std::string out;
    int buffer = 0;
    int bits = 0;
    for (char c : in) {
        if (c == '=' || c == '\n' || c == '\r') continue;
        const int v = table[(unsigned char)c];
        if (v < 0) continue;
        buffer = (buffer << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((buffer >> bits) & 0xFF));
        }
    }
    return out;
}

bool Sha256Bytes(const std::string& data, std::vector<unsigned char>* out) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) return false;
    out->assign(32, 0);
    const bool ok = BCRYPT_SUCCESS(BCryptHash(alg, nullptr, 0,
        reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())), (ULONG)data.size(), out->data(), 32));
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

std::string Sha256HexOf(const std::string& data) {
    std::vector<unsigned char> digest;
    if (!Sha256Bytes(data, &digest)) return {};
    static const char* k = "0123456789abcdef";
    std::string hex;
    for (unsigned char c : digest) { hex.push_back(k[c >> 4]); hex.push_back(k[c & 0xF]); }
    return hex;
}

bool VerifyResponseSig(const std::string& pubkeyHex, const std::string& body, const std::string& sigB64) {
    VMP_BEGIN(Ultra, "gate_verify");
    if (pubkeyHex.size() != 130) return false;
    auto unhex = [](const std::string& h, std::vector<unsigned char>* out) {
        out->clear();
        if (h.size() % 2) return false;
        for (size_t i = 0; i < h.size(); i += 2) {
            char* end = nullptr;
            const long v = strtol(h.substr(i, 2).c_str(), &end, 16);
            if (!end || *end) return false;
            out->push_back((unsigned char)v);
        }
        return true;
    };
    std::vector<unsigned char> pub;
    if (!unhex(pubkeyHex, &pub) || pub.size() != 65 || pub[0] != 0x04) return false;
    std::string sigRaw = Base64UrlDecode(sigB64);
    if (sigRaw.size() != 64) return false;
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
                                                  reinterpret_cast<PUCHAR>(sigRaw.data()),
                                                  (ULONG)sigRaw.size(), 0));
    }
    if (key) BCryptDestroyKey(key);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
    VMP_END();
}

bool AesGcmOpen(const std::string& key, const std::string& sealed, const std::string& aad,
                std::string* plain) {
    if (key.size() != 32 || sealed.size() < 12 + 16) return false;
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0))) return false;
    BCRYPT_KEY_HANDLE hkey = nullptr;
    const wchar_t* mode = BCRYPT_CHAIN_MODE_GCM;
    bool ok = BCRYPT_SUCCESS(BCryptSetProperty(alg, BCRYPT_CHAINING_MODE,
                                               reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(mode)),
                                               sizeof(BCRYPT_CHAIN_MODE_GCM), 0)) &&
              BCRYPT_SUCCESS(BCryptGenerateSymmetricKey(
                  alg, &hkey, nullptr, 0,
                  reinterpret_cast<PUCHAR>(const_cast<char*>(key.data())), (ULONG)key.size(), 0));
    if (ok) {
        const unsigned char* nonce = reinterpret_cast<const unsigned char*>(sealed.data());
        const size_t ctLen = sealed.size() - 12 - 16;
        const unsigned char* ct = nonce + 12;
        const unsigned char* tag = ct + ctLen;

        BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
        BCRYPT_INIT_AUTH_MODE_INFO(info);
        info.pbNonce = const_cast<PUCHAR>(nonce);
        info.cbNonce = 12;
        info.pbTag = const_cast<PUCHAR>(tag);
        info.cbTag = 16;
        info.pbAuthData = aad.empty() ? nullptr : reinterpret_cast<PUCHAR>(const_cast<char*>(aad.data()));
        info.cbAuthData = (ULONG)aad.size();

        std::string out;
        out.resize(ctLen);
        ULONG done = 0;
        ok = BCRYPT_SUCCESS(BCryptDecrypt(hkey, const_cast<PUCHAR>(ct), (ULONG)ctLen, &info, nullptr, 0,
                                          reinterpret_cast<PUCHAR>(out.data()), (ULONG)out.size(), &done,
                                          0));
        if (ok) {
            out.resize(done);
            *plain = out;
        }
    }
    if (hkey) BCryptDestroyKey(hkey);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

// ------------------------------------------------------------------- HTTP --

bool HttpResponse(const std::string& body, DWORD status, std::string* out) {
    *out = body;
    return status == 200;
}

bool HttpCall(const std::string& method, const std::string& path, const std::string& body,
              const std::string& session, std::string* response, std::string* error) {
    std::wstring baseUrl = Widen(g_cfg.server);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    wchar_t basePath[1024] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 255;
    uc.lpszUrlPath = basePath;
    uc.dwUrlPathLength = 1023;
    if (!WinHttpCrackUrl(baseUrl.c_str(), 0, 0, &uc)) {
        if (error) *error = "bad_server";
        return false;
    }
    const bool https = uc.nScheme == INTERNET_SCHEME_HTTPS;
    if (!https) { if (error) *error = "https_required"; return false; }
    const bool pinned = !g_cfg.pin.empty();
    if (pinned) {
        const auto p = pinned_http::Call(g_cfg.server, method, path, g_cfg.pin, session, "", "", body);
        if (p.ok) *response = p.body; else if (error) *error = p.error;
        return p.ok;
    }
    std::wstring fullPath = std::wstring(basePath, uc.dwUrlPathLength) + Widen(path);

    HINTERNET hs = WinHttpOpen(L"Apotheosis/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME,
                               WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hs) {
        if (error) *error = "winhttp_open";
        return false;
    }
    WinHttpSetTimeouts(hs, 5000, 5000, 5000, 5000);
    HINTERNET hc = WinHttpConnect(hs, std::wstring(host, uc.dwHostNameLength).c_str(), uc.nPort, 0);
    HINTERNET hr = hc ? WinHttpOpenRequest(hc, Widen(method).c_str(), fullPath.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           https ? WINHTTP_FLAG_SECURE : 0)
                      : nullptr;
    bool ok = false;
    if (hr) {
        DWORD disableRedirects = WINHTTP_DISABLE_REDIRECTS;
        if (!WinHttpSetOption(hr, WINHTTP_OPTION_DISABLE_FEATURE, &disableRedirects, sizeof(disableRedirects))) {
            if (error) *error = "redirect_control_failed";
            WinHttpCloseHandle(hr); if (hc) WinHttpCloseHandle(hc); WinHttpCloseHandle(hs); return false;
        }
        if (!session.empty()) {
            std::wstring header = L"X-Session: " + Widen(session) + L"\r\n";
            WinHttpAddRequestHeaders(hr, header.c_str(), (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
        }
        if (!body.empty()) {
            WinHttpAddRequestHeaders(hr, L"Content-Type: application/json\r\n", (DWORD)-1,
                                     WINHTTP_ADDREQ_FLAG_ADD);
        }
        BOOL sent = WinHttpSendRequest(hr, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                       body.empty() ? nullptr : const_cast<char*>(body.data()),
                                       (DWORD)body.size(), (DWORD)body.size(), 0);
        if (sent && WinHttpReceiveResponse(hr, nullptr)) {
            DWORD status = 0;
            DWORD len = sizeof(status);
            WinHttpQueryHeaders(hr, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &len, WINHTTP_NO_HEADER_INDEX);
            std::string collected;
            DWORD avail = 0;
            do {
                avail = 0;
                if (!WinHttpQueryDataAvailable(hr, &avail) || avail == 0) break;
                std::string chunk(avail, '\0');
                DWORD got = 0;
                if (!WinHttpReadData(hr, chunk.data(), avail, &got)) break;
                chunk.resize(got);
                collected += chunk;
            } while (avail > 0);
            if (status == 200) {
                *response = collected;
                ok = true;
            } else if (error) {
                *error = "http_" + std::to_string(status);
            }
        } else if (error) {
            *error = "send_failed";
        }
        WinHttpCloseHandle(hr);
    } else if (error) {
        *error = "winhttp_request";
    }
    if (hc) WinHttpCloseHandle(hc);
    WinHttpCloseHandle(hs);
    return ok;
}

std::string RandomHex(size_t bytes) {
    std::vector<unsigned char> buf(bytes);
    BCryptGenRandom(nullptr, buf.data(), (ULONG)buf.size(), BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    return Hex(buf.data(), buf.size());
}

__declspec(noinline) std::string MakeEnvelope(const std::string& body) {
    VMP_BEGIN(Mutation, "envelope_make");
    const long long ts = (long long)time(nullptr);
    const std::string nonce = RandomHex(16);
    const std::string material = "v1." + std::to_string(ts) + "." + nonce + "." + body;
    const std::string sig = HmacHex(g_cfg.secret, material);
    return "{\"v\":1,\"ts\":" + std::to_string(ts) + ",\"nonce\":\"" + nonce + "\",\"body\":" + body +
           ",\"sig\":\"" + sig + "\"}";
    VMP_END();
}

// 从响应里切出 body 原文并验签（与服务端信封同一套规则）。
__declspec(noinline) bool OpenEnvelope(const std::string& response, std::string* body, std::string* error = nullptr) {
    VMP_BEGIN(Ultra, "envelope_open");
    if (error) *error = "response_envelope_invalid";
    const std::string marker = "\"body\":";
    const size_t pos = response.find(marker);
    if (pos == std::string::npos) return false;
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
    if (depth != 0) return false;
    const std::string raw = response.substr(start, i - start);

    auto findKey = [&](const char* key) {
        const std::string needle = std::string("\"") + key + "\":";
        const size_t p = response.find(needle);
        if (p == std::string::npos) return std::string();
        size_t s = p + needle.size();
        while (s < response.size() && isspace((unsigned char)response[s])) ++s;
        if (s < response.size() && response[s] == '"') {
            const size_t e = response.find('"', s + 1);
            return response.substr(s + 1, e - s - 1);
        }
        size_t e = s;
        while (e < response.size() && (isdigit((unsigned char)response[e]) || response[e] == '.')) ++e;
        return response.substr(s, e - s);
    };

    const std::string sig = findKey("sig");
    const std::string nonce = findKey("nonce");
    const std::string ts = findKey("ts");
    if (sig.empty() || nonce.empty() || ts.empty()) return false;

    const std::string material = "v1." + ts + "." + nonce + "." + raw;
    const long long stamp = atoll(ts.c_str());
    if (stamp < (long long)time(nullptr) - 120 || stamp > (long long)time(nullptr) + 120) {
        if (error) *error = "response_clock_skew";
        return false;
    }
    if (g_cfg.pubkey.empty() || !VerifyResponseSig(g_cfg.pubkey, material, findKey("sig2"))) {
        if (error) *error = "response_signature_invalid";
        return false;
    }
    *body = raw;
    if (error) error->clear();
    return true;
    VMP_END();
}

// JSON 取值（只需要几个标量字段，避免引第三方库）
std::string JsonString(const std::string& json, const std::string& key) {
    const std::string needle = "\"" + key + "\":";
    size_t p = json.find(needle);
    if (p == std::string::npos) return {};
    size_t s = p + needle.size();
    while (s < json.size() && isspace((unsigned char)json[s])) ++s;
    if (s < json.size() && json[s] == '"') {
        std::string out;
        for (size_t i = s + 1; i < json.size(); ++i) {
            if (json[i] == '\\' && i + 1 < json.size()) { out.push_back(json[++i]); continue; }
            if (json[i] == '"') break;
            out.push_back(json[i]);
        }
        return out;
    }
    size_t e = s;
    while (e < json.size() && (isdigit((unsigned char)json[e]) || json[e] == '-')) ++e;
    return json.substr(s, e - s);
}

// ---------------------------------------------------------------- ini/缓存 --

std::string ReadAll(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return {};
    std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    return s;
}

void WriteAll(const fs::path& p, const std::string& s) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(s.data(), (std::streamsize)s.size());
}

std::string IniGet(const std::string& ini, const std::string& key, const std::string& def = "") {
    const std::string needle = key + "=";
    size_t pos = 0;
    while (pos < ini.size()) {
        size_t end = ini.find('\n', pos);
        if (end == std::string::npos) end = ini.size();
        std::string line = ini.substr(pos, end - pos);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        const size_t lead = line.find_first_not_of(" \t");
        if (lead != std::string::npos) line.erase(0, lead);
        if (line.rfind(needle, 0) == 0) return line.substr(needle.size());
        pos = end + 1;
    }
    return def;
}

std::string ComputeHwid() {
    std::string material;
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", 0, KEY_QUERY_VALUE,
                      &key) == ERROR_SUCCESS) {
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

}  // namespace

bool CleanLegacyModelCacheAt(const std::wstring& appDir) {
    const fs::path models = fs::path(appDir) / L"models";
    const fs::path cache = models / L"decrypted";
    for (const auto& path : {models, cache}) {
        DWORD attr = GetFileAttributesW(path.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES) {
            const DWORD err = GetLastError();
            return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
        }
        if (!(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return false;
    }
    std::error_code ec;
    fs::directory_iterator it(cache, ec), end;
    if (ec) return false;
    for (; it != end; it.increment(ec)) {
        if (ec) return false;
        const fs::path file = it->path();
        std::wstring ext = file.extension().wstring();
        for (auto& c : ext) c = static_cast<wchar_t>(towlower(c));
        if (ext != L".onnx" && ext != L".engine" && ext != L".keyexp") continue;
        DWORD attr = GetFileAttributesW(file.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))) return false;
        if (!DeleteFileW(file.c_str())) return false;
    }
    return !ec;
}

namespace {
bool ReadOneTimeSessionTicket(const std::string& ticketId, std::string* sessionOut) {
    if (!sessionOut || ticketId.size() != 32) return false;
    for (char c : ticketId) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    }
    const fs::path filePath = DataDir() / (L"handoff_" + Widen(ticketId) + L".bin");
    const std::string cipher = ReadAll(filePath);
    DeleteFileW(filePath.c_str()); // 无论成败立即销毁一次性票据
    if (cipher.empty()) return false;
    DATA_BLOB inBlob{static_cast<DWORD>(cipher.size()),
                     reinterpret_cast<BYTE*>(const_cast<char*>(cipher.data()))};
    DATA_BLOB outBlob{};
    if (!CryptUnprotectData(&inBlob, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &outBlob) ||
        !outBlob.pbData || !outBlob.cbData) {
        return false;
    }
    std::string plain(reinterpret_cast<const char*>(outBlob.pbData), outBlob.cbData);
    SecureZeroMemory(outBlob.pbData, outBlob.cbData);
    LocalFree(outBlob.pbData);
    const size_t sep = plain.find('|');
    if (sep == std::string::npos) {
        SecureZeroMemory(plain.data(), plain.size());
        return false;
    }
    const long long ts = atoll(plain.substr(0, sep).c_str());
    const long long nowSec = static_cast<long long>(time(nullptr));
    const std::string tok = plain.substr(sep + 1);
    SecureZeroMemory(plain.data(), plain.size());
    // 仅允许 60 秒内的一次性交接票据，防重放
    if (ts <= 0 || nowSec - ts > 60 || ts - nowSec > 60) return false;
    if (tok.size() != 66 || tok[0] != 's' || tok[1] != '_') return false;
    *sessionOut = tok;
    return true;
}
}  // namespace

__declspec(noinline) bool AdoptSessionFromCommandLine(int argc, char** argv) {
    VMP_BEGIN(Ultra, "session_adopt");
    if (!kLocalTestBuild && (!CheckImageIntegrity() || CheckDebuggerDynamic())) {
        PoisonVaultAndScheduleAbort(true);
        return false;
    }
    const std::string handleFlag = VMP_STR_A("--session-handle");
    const std::string ticketFlag = VMP_STR_A("--session-ticket");
    std::string session;
    std::string ticketId;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i] ? argv[i] : "";
        if (arg == handleFlag && i + 1 < argc) {
            char* end = nullptr;
            const unsigned long long value = _strtoui64(argv[++i], &end, 10);
            if (end && !*end && value) {
                HANDLE pipe = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(value));
                if (GetFileType(pipe) == FILE_TYPE_PIPE) {
                    char token[256] = {};
                    DWORD totalRead = 0;
                    while (totalRead < 66) {
                        DWORD chunk = 0;
                        const BOOL ok = ReadFile(pipe, token + totalRead,
                                                 static_cast<DWORD>(sizeof(token) - totalRead),
                                                 &chunk, nullptr);
                        if (!ok || chunk == 0) break;
                        totalRead += chunk;
                    }
                    CloseHandle(pipe);
                    if (totalRead == 66 && token[0] == 's' && token[1] == '_') {
                        session.assign(token, totalRead);
                    }
                    SecureZeroMemory(token, sizeof(token));
                }
            }
        } else if (arg == ticketFlag && i + 1 < argc) {
            ticketId = argv[++i] ? argv[i] : "";
        }
    }
    // 无论管道是否成功，都顺手消费/清理一次性票据；若管道被杀软剥离则自动从 DPAPI 票据接管
    if (!ticketId.empty()) {
        std::string fallbackSession;
        const bool ticketOk = ReadOneTimeSessionTicket(ticketId, &fallbackSession);
        if (session.empty() && ticketOk) {
            session = std::move(fallbackSession);
        }
        if (!fallbackSession.empty()) {
            SecureZeroMemory(fallbackSession.data(), fallbackSession.size());
        }
    }

    // license.ini 可能在主程序旁，也可能在客户端根目录（app\ 的上一层）
    const std::wstring iniName = VMP_STR_W(L"license.ini");
    fs::path iniPath = ExeDir() / iniName;
    std::error_code iniEc;
    if (!fs::exists(iniPath, iniEc)) {
        const fs::path alt = ExeDir().parent_path() / iniName;
        if (fs::exists(alt, iniEc)) iniPath = alt;
    }
    const std::string ini = ReadAll(iniPath);
    g_cfg.server = VMP_STR_A(APOTH_SERVER);
    g_cfg.secret = VMP_STR_A(APOTH_K1);
    g_cfg.insecure = false;
    g_cfg.offlineGrace = atoi(IniGet(ini, VMP_STR_A("offline_grace"), "1800").c_str());
    g_cfg.pubkey = VMP_STR_A(APOTH_RESP_PUB);
    g_cfg.pin = VMP_STR_A(APOTH_PIN);
    g_cfg.hwid = ComputeHwid();
    g_cfg.session = session;
    g_cfg.loaded = !g_cfg.secret.empty() && !g_cfg.pubkey.empty();

    if (session.empty() || !g_cfg.loaded) {
        const std::wstring msg = VMP_STR_W(L"请通过 ApotheosisLauncher 启动。\n\n直接运行主程序无法通过授权校验。");
        const std::wstring title = VMP_STR_W(L"Apotheosis");
        MessageBoxW(nullptr, msg.c_str(), title.c_str(), MB_ICONWARNING | MB_OK);
        return false;
    }
    return true;
    VMP_END();
}

__declspec(noinline) bool VerifySession(std::string* error, int* sessionTtlSeconds) {
    VMP_BEGIN(Ultra, "session_verify");
    if (error) error->clear();
    if (sessionTtlSeconds) *sessionTtlSeconds = 0;
    if (!kLocalTestBuild && (!CheckImageIntegrity() || CheckDebuggerDynamic())) {
        PoisonVaultAndScheduleAbort(false);
        if (error) *error = VMP_STR_A("integrity_failed");
        return false;
    }
    if (!g_cfg.loaded) {
        if (error) *error = VMP_STR_A("license_not_loaded");
        return false;
    }

    // 先试网络复核（携带当前加固构建号，支持服务端最低版本校验与运行期令牌签发）
    const std::string buildTag = VMP_STR_A("20261209-v3");
    const std::string body = "{\"hwid\":\"" + g_cfg.hwid + "\",\"uptime\":0,\"build\":\"" + buildTag + "\"}";
    std::string response;
    std::string httpError;
    const std::string request = MakeEnvelope(body);
    const std::string reqNonce = JsonString(request, "nonce");
    const std::string endpoint = VMP_STR_A("/v1/auth/heartbeat");
    if (HttpCall("POST", endpoint, request, g_cfg.session, &response, &httpError)) {
        std::string inner;
        if (!OpenEnvelope(response, &inner, error)) return false;
        if (JsonString(inner, "request_nonce") != reqNonce) {
            if (error) *error = VMP_STR_A("response_nonce_mismatch");
            return false;
        }
        if (inner.find("\"ok\":true") == std::string::npos) {
            if (error) *error = VMP_STR_A("session_rejected");
            return false;
        }
        const std::string rtTok = JsonString(inner, "runtime_token");
        const std::string rtExpStr = JsonString(inner, "runtime_exp");
        if (!rtTok.empty() || !rtExpStr.empty()) {
            const long long rtExp = atoll(rtExpStr.c_str());
            const std::string expectedTok = HmacHex(
                g_cfg.secret,
                "rt.v1|" + g_cfg.session + "|" + g_cfg.hwid + "|" + reqNonce + "|" + rtExpStr);
            if (rtTok.empty() || rtExp <= (long long)time(nullptr) - 120 || rtTok != expectedTok) {
                if (error) *error = VMP_STR_A("runtime_token_invalid");
                return false;
            }
        }
        const int ttl = atoi(JsonString(inner, "expires_in").c_str());
        const uint32_t degradeMask = ParseDegradeMaskFromInner(inner);
        if (sessionTtlSeconds) *sessionTtlSeconds = ttl;
        {
            std::lock_guard<std::mutex> lock(g_vault.mtx);
            SealVaultLocked(g_cfg.session, g_cfg.hwid, g_cfg.secret, ttl, degradeMask);
        }
        return true;
    }

    if (error) *error = httpError;
    return false;
    VMP_END();
}

__declspec(noinline) bool StartupGate(int argc, char** argv, int* sessionTtlSeconds) {
    VMP_BEGIN(Ultra, "startup_gate");
    if (sessionTtlSeconds) *sessionTtlSeconds = 0;
    if (kLocalTestBuild) return true;

    if (!CheckImageIntegrity() || CheckDebuggerDynamic()) {
        PoisonVaultAndScheduleAbort(true);
        return false;
    }

    wchar_t exePath[32768] = {};
    const DWORD exePathLen = GetModuleFileNameW(nullptr, exePath, 32768);
    if (!exePathLen || exePathLen >= 32768 ||
        !CleanLegacyModelCacheAt(fs::path(exePath).parent_path().wstring())) {
        const std::wstring msg = VMP_STR_W(L"旧模型明文缓存清理失败，请检查 models\\decrypted 目录。");
        const std::wstring title = VMP_STR_W(L"Apotheosis");
        MessageBoxW(nullptr, msg.c_str(), title.c_str(), MB_ICONERROR | MB_OK);
        return false;
    }

    if (!AdoptSessionFromCommandLine(argc, argv)) {
        return false;
    }

    std::string startupError;
    int ttl = 0;
    const uint32_t entropy = static_cast<uint32_t>(RandomU64() & 0xFFFFFFFFULL);
    const bool ok = CheckStartupAuthorization(
        [&](std::string* err) { return VerifySession(err, &ttl); },
        [](int delayMs) { std::this_thread::sleep_for(std::chrono::milliseconds(delayMs)); },
        entropy, &startupError);
    if (!ok) {
        const std::wstring prefix = IsTransientAuthorizationError(startupError)
            ? VMP_STR_W(L"授权服务器连接失败，请检查网络或加速器后重试。\n\n错误：")
            : VMP_STR_W(L"授权校验未通过。\n\n请通过 ApotheosisLauncher 重新登录后启动。\n错误：");
        const std::wstring title = VMP_STR_W(L"Apotheosis");
        const std::wstring message = prefix + std::wstring(startupError.begin(), startupError.end());
        MessageBoxW(nullptr, message.c_str(), title.c_str(), MB_ICONERROR | MB_OK);
        return false;
    }

    bool vaultValid = false;
    {
        std::lock_guard<std::mutex> lock(g_vault.mtx);
        vaultValid = ValidateVaultLocked(GetTickCount64());
    }
    if (!vaultValid || !CheckImageIntegrity() || CheckDebuggerDynamic()) {
        PoisonVaultAndScheduleAbort(true);
        return false;
    }

    if (sessionTtlSeconds) *sessionTtlSeconds = ttl;
    StartRuntimeWatchdog();
    return true;
    VMP_END();
}

void StopRuntimeWatchdog() {
    g_vault.watchdogStop.store(true, std::memory_order_release);
    std::thread toJoin;
    {
        std::lock_guard<std::mutex> lock(g_vault.mtx);
        if (g_vault.watchdogThread.joinable()) {
            toJoin = std::move(g_vault.watchdogThread);
        }
    }
    if (toJoin.joinable()) {
        toJoin.join();
    }
}

__declspec(noinline) bool VerifyRuntimeGate(std::uint32_t siteTag, bool deepCheck) {
    VMP_BEGIN(Ultra, "runtime_gate");
    if (kLocalTestBuild) return true;
    (void)siteTag;
    CheckPendingPoisonAbort();
    if (!CheckImageIntegrity()) {
        PoisonVaultAndScheduleAbort(false);
        return false;
    }
    if (deepCheck && CheckDebuggerDynamic()) {
        PoisonVaultAndScheduleAbort(false);
        return false;
    }
    bool valid = false;
    {
        std::lock_guard<std::mutex> lock(g_vault.mtx);
        valid = ValidateVaultLocked(GetTickCount64());
    }
    if (!valid) {
        PoisonVaultAndScheduleAbort(false);
        return false;
    }
    return true;
    VMP_END();
}

__declspec(noinline) std::uint64_t DeriveOutputMask(std::uint32_t salt) {
    VMP_BEGIN(Mutation, "output_mask");
    if (kLocalTestBuild) return ExpectedOutputMask(salt);
    CheckPendingPoisonAbort();
    bool valid = false;
    {
        std::lock_guard<std::mutex> lock(g_vault.mtx);
        valid = ValidateVaultLocked(GetTickCount64());
    }
    if (!valid) {
        PoisonVaultAndScheduleAbort(false);
        return Mix64(static_cast<uint64_t>(salt) ^ 0xDEAD10CCULL);
    }
    return ExpectedOutputMask(salt);
    VMP_END();
}

void RevokeRuntimeLease() {
    std::lock_guard<std::mutex> lock(g_vault.mtx);
    ClearVaultLocked();
}

__declspec(noinline) bool ApplyHeartbeatPolicyResult(bool authorized, int sessionTtlSeconds,
                                                     const std::string& error,
                                                     unsigned* consecutiveFailures,
                                                     unsigned failureLimit) {
    VMP_BEGIN(Ultra, "heartbeat_apply");
    if (kLocalTestBuild) return false;
    if (!CheckImageIntegrity() || CheckDebuggerDynamic()) {
        PoisonVaultAndScheduleAbort(false);
        return true;
    }
    if (authorized) {
        if (consecutiveFailures) *consecutiveFailures = 0;
        std::lock_guard<std::mutex> lock(g_vault.mtx);
        if (ValidateVaultLocked(GetTickCount64())) {
            const uint32_t curDegrade = g_vault.degradeMask.load(std::memory_order_acquire);
            SealVaultLocked(g_cfg.session, g_cfg.hwid, g_cfg.secret, sessionTtlSeconds, curDegrade);
            return false;
        }
        // Vault was tampered or unsealed despite authorized=true
        PoisonVaultAndScheduleAbort(false);
        return true;
    }
    // 服务端明确拒绝/封禁/版本过旧：0 容忍立即吊销，不等 3 次重试
    if (IsAuthoritativeRevocationError(error)) {
        RevokeRuntimeLease();
        return true;
    }
    unsigned count = consecutiveFailures ? *consecutiveFailures : 0;
    if (count < failureLimit) ++count;
    if (consecutiveFailures) *consecutiveFailures = count;
    if (count >= failureLimit) {
        RevokeRuntimeLease();
        return true;
    }
    return false;
    VMP_END();
}

bool IsRuntimePoisoned() {
    if (kLocalTestBuild) return false;
    return g_vault.poisonDeadlineMs.load(std::memory_order_acquire) != 0;
}

__declspec(noinline) bool ApplyRuntimeOutputGate(bool isTrigger) {
    VMP_BEGIN(Mutation, "aim_gate");
    if (kLocalTestBuild) return true;
    if (g_vault.poisonDeadlineMs.load(std::memory_order_acquire) != 0) return false;
    const uint64_t k = g_vault.fastGateKey.load(std::memory_order_acquire);
    const uint64_t t = g_vault.fastGateToken.load(std::memory_order_acquire);
    if (k == 0 || t != Mix64(k ^ kFastGateSalt)) return false;
    // 确保后台隐蔽守卫线程没有被挂起或强杀（20 秒内必须有活体刷新，零延迟纯原子读）
    const uint64_t lastWd = g_vault.lastWatchdogTickMs.load(std::memory_order_acquire);
    if (lastWd == 0 || GetTickCount64() - lastWd > 20000ULL) return false;
    const uint32_t deg = g_vault.degradeMask.load(std::memory_order_acquire);
    if (isTrigger && (deg & kDegradeTrigger) != 0) return false;
    if (!isTrigger && (deg & kDegradeAim) != 0) return false;
    return true;
    VMP_END();
}

void NotifySessionExpired(const std::string& stage, const std::string& error) {
    const std::string detail = stage + ": " + error;
    const std::wstring prefix = VMP_STR_W(L"授权校验已失效，程序将退出。\n\n请检查账号状态/网络连接并重新登录。\n错误：");
    const std::wstring title = VMP_STR_W(L"Apotheosis");
    const std::wstring message = prefix + std::wstring(detail.begin(), detail.end());
    MessageBoxW(nullptr, message.c_str(), title.c_str(), MB_ICONWARNING | MB_OK);
}

const std::string& SessionId() { return g_cfg.session; }

// ---------------------------------------------------------------- 模型保险库 --

namespace {

struct ApomHeader {
    std::string id;
    int chunk = 0;
    std::string base;
};

// 读取 APOM v3 头（magic/ver/chunk/base/idLen/id）
bool ReadApomHeader(const fs::path& file, ApomHeader* out) {
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    char head[19] = {};
    in.read(head, sizeof(head));
    if (in.gcount() != (std::streamsize)sizeof(head)) return false;
    if (memcmp(head, "APOM", 4) != 0 || head[4] != 3) return false;
    out->chunk = (int)((unsigned char)head[5] | ((unsigned char)head[6] << 8) |
                       ((unsigned char)head[7] << 16) | ((unsigned char)head[8] << 24));
    out->base.assign(head + 9, 8);
    const int idLen = (unsigned char)head[17] | ((unsigned char)head[18] << 8);
    if (idLen <= 0 || idLen > 200) return false;
    std::string id(idLen, '\0');
    in.read(id.data(), idLen);
    if (in.gcount() != idLen) return false;
    out->id = id;
    return true;
}

// 向服务端要一个模型的内容密钥（失败返回空）
__declspec(noinline) bool FetchContentKey(const std::string& modelId, std::string* contentKey, long long* expireAt, std::string* sha256,
                     std::string* error = nullptr) {
    VMP_BEGIN(Ultra, "model_key_fetch");
    if (kLocalTestBuild) {
        if (error) *error = "local_build_requires_plain_model";
        return false;
    }
    if (!VerifyRuntimeGate(0x9C44E2A7u, true)) {
        if (error) *error = VMP_STR_A("runtime_gate_failed");
        return false;
    }
    const std::string body = "{\"model_id\":\"" + modelId + "\"}";
    std::string resp;
    std::string err;
    const std::string request = MakeEnvelope(body);
    const std::string endpoint = VMP_STR_A("/v1/model/key");
    if (!HttpCall("POST", endpoint, request, g_cfg.session, &resp, &err)) {
        if (error) *error = err;
        return false;
    }
    std::string inner;
    if (!OpenEnvelope(resp, &inner, error)) return false;
    if (JsonString(inner, "request_nonce") != JsonString(request, "nonce")) {
        if (error) *error = VMP_STR_A("response_nonce_mismatch");
        return false;
    }
    const std::string wrapped = JsonString(inner, "key");
    const std::string licenseId = JsonString(inner, "license_id");
    const long long expire = atoll(JsonString(inner, "expire_at").c_str());
    const std::string expectedHash = JsonString(inner, "sha256");
    if (wrapped.empty() || licenseId.empty() || expire <= (long long)time(nullptr) || expectedHash.size() != 64) {
        if (error) *error = VMP_STR_A("model_key_invalid_or_expired");
        return false;
    }

    const std::string wrapKey = HkdfSha256(g_cfg.secret, "wrap/" + modelId + "|" + g_cfg.hwid + "|" + licenseId,
                                           std::to_string(expire), 32);
    if (!AesGcmOpen(wrapKey, Base64UrlDecode(wrapped),
                    "model-key|" + modelId + "|" + g_cfg.hwid + "|" + licenseId, contentKey)) {
        if (error) *error = VMP_STR_A("model_key_unwrap_failed");
        return false;
    }
    if (expireAt) *expireAt = expire;
    if (sha256) *sha256 = expectedHash;
    return true;
    VMP_END();
}

// APOM is authenticated against the server's signed full-file hash before decryption.
}  // namespace

__declspec(noinline) bool VerifyModelAuthorization(const std::string& path, std::string* error) {
    VMP_BEGIN(Mutation, "model_auth");
    if (error) error->clear();
    if (!kLocalTestBuild && !VerifyRuntimeGate(0x6D21A803u, false)) {
        if (error) *error = VMP_STR_A("runtime_gate_failed");
        return false;
    }
    const fs::path file = fs::u8path(path);
    if (file.extension() != ".apom") return true;
    ApomHeader header;
    std::string key, hash;
    long long expire = 0;
    if (!ReadApomHeader(file, &header)) {
        if (error) *error = VMP_STR_A("model_header_invalid");
        return false;
    }
    if (!FetchContentKey(header.id, &key, &expire, &hash, error)) return false;
    if (!key.empty()) SecureZeroMemory(key.data(), key.size());
    return true;
    VMP_END();
}

__declspec(noinline) bool DecryptModel(const std::string& path, std::vector<uint8_t>* plain) {
    VMP_BEGIN(Ultra, "model_decrypt");
    if (!plain) return false;
    plain->clear();
    if (!kLocalTestBuild && !VerifyRuntimeGate(0x55B9F01Cu, true)) {
        return false;
    }
    const fs::path file = fs::u8path(path);
    ApomHeader header;
    if (!ReadApomHeader(file, &header)) return false;
    std::string key, expectedHash;
    long long expire = 0;
    if (!FetchContentKey(header.id, &key, &expire, &expectedHash)) return false;
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const auto size = in.tellg();
    if (size <= 0 || static_cast<unsigned long long>(size) > 0xffffffffULL) return false;
    std::string data(static_cast<size_t>(size), '\0');
    in.seekg(0);
    if (!in.read(data.data(), static_cast<std::streamsize>(data.size()))) return false;
    std::vector<unsigned char> digest;
    if (!Sha256Bytes(data, &digest) || Hex(digest.data(), digest.size()) != expectedHash) return false;
    size_t pos = 19 + header.id.size();
    unsigned int index = 0;
    while (pos < data.size()) {
        if (data.size() - pos < 4) { plain->clear(); return false; }
        const auto* p = reinterpret_cast<const unsigned char*>(data.data() + pos);
        const unsigned int n = (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24);
        pos += 4;
        if (n < 28 || n > (64u << 20) || n > data.size() - pos) { plain->clear(); return false; }
        std::string block;
        if (!AesGcmOpen(key, data.substr(pos, n), header.id + "|" + std::to_string(index), &block)) {
            plain->clear(); return false;
        }
        plain->insert(plain->end(), block.begin(), block.end());
        SecureZeroMemory(block.data(), block.size());
        pos += n;
        ++index;
    }
    SecureZeroMemory(key.data(), key.size());
    return index > 0;
    VMP_END();
}

std::string ResolveModelPath(const std::string& configuredName) {
    return configuredName;
}

}  // namespace license
