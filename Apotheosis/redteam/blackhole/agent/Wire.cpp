#include "Wire.h"

#include <windows.h>
#include <winhttp.h>
#include <ws2tcpip.h>
#include <wincrypt.h>

#include <cstdlib>
#include <ctime>
#include <string>
#include <vector>

#include "Common.h"
#include "Vmp.h"
#include "MiniJson.h"

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "crypt32.lib")

namespace bh {
namespace {

std::string Sha256HexBytes(const unsigned char* data, size_t len) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) return {};
    unsigned char digest[32] = {};
    const bool ok = BCRYPT_SUCCESS(BCryptHash(alg, nullptr, 0, const_cast<PUCHAR>(data), (ULONG)len,
                                              digest, sizeof(digest)));
    BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) return {};
    static const char* k = "0123456789abcdef";
    std::string hex;
    for (unsigned char c : digest) { hex.push_back(k[c >> 4]); hex.push_back(k[c & 0xF]); }
    return hex;
}

struct UrlParts {
    bool https = false;
    std::wstring host;
    INTERNET_PORT port = 0;
    std::wstring path;
};

bool ParseUrl(const std::string& url, UrlParts* out) {
    std::wstring w = Widen(url);
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    wchar_t path[1024] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 1023;
    if (!WinHttpCrackUrl(w.c_str(), 0, 0, &uc)) return false;
    out->https = uc.nScheme == INTERNET_SCHEME_HTTPS;
    out->host.assign(host, uc.dwHostNameLength);
    out->port = uc.nPort;
    out->path.assign(path, uc.dwUrlPathLength);
    if (out->path.empty()) out->path = L"/";
    return true;
}

// 极简 HTTP 客户端：一个请求一个连接，够用且没有状态。
bool HttpRequest(const AgentConfig& cfg, const std::wstring& method, const std::string& path,
                 const std::string& body, std::string* response, std::string* error) {
    UrlParts parts;
    if (!ParseUrl(cfg.server, &parts)) {
        if (error) *error = "bad_server_url";
        return false;
    }
    HINTERNET session = WinHttpOpen(L"ApotheosisAgent/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        // 退回同步模式（ASYNC 失败时）
        session = WinHttpOpen(L"ApotheosisAgent/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    if (!session) {
        if (error) *error = "winhttp_open_failed";
        return false;
    }
    // 不跟随系统代理：否则会被自己设的黑洞代理套住，指令就再也拉不到
    HINTERNET connect = WinHttpConnect(session, parts.host.c_str(), parts.port, 0);
    if (!connect) {
        if (error) *error = "winhttp_connect_failed";
        WinHttpCloseHandle(session);
        return false;
    }
    const std::string methodStr = Narrow(method);
    std::wstring fullPath = parts.path + Widen(path);   // base path + 接口路径
    while (fullPath.size() > 1 && fullPath[0] == L'/' && fullPath[1] == L'/') fullPath.erase(fullPath.begin());
    const DWORD flags = parts.https ? WINHTTP_FLAG_SECURE : 0;
    const bool pinned = !cfg.pin.empty() && parts.https;
    const bool relaxTls = pinned || (cfg.insecureTls && parts.https);

    // 证书固定必须在发出任何凭据之前完成。
    // 做法：先在同一 connect 上打一个零凭据的探针请求（/healthz），
    // 握手完成、校验指纹，通过后再发真实请求；WinHTTP 会复用这条已验证的连接。
    if (pinned) {
        HINTERNET probe = WinHttpOpenRequest(connect, L"GET", L"/healthz", nullptr,
                                             WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                             WINHTTP_FLAG_SECURE);
        bool verified = false;
        if (probe) {
            DWORD opts = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                         SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
            WinHttpSetOption(probe, WINHTTP_OPTION_SECURITY_FLAGS, &opts, sizeof(opts));
            const BOOL probed = WinHttpSendRequest(probe, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                                   nullptr, 0, 0, 0) &&
                                WinHttpReceiveResponse(probe, nullptr);
            if (probed) {
                PCCERT_CONTEXT certCtx = nullptr;
                DWORD ctxSize = sizeof(certCtx);
                if (WinHttpQueryOption(probe, WINHTTP_OPTION_SERVER_CERT_CONTEXT, &certCtx, &ctxSize) && certCtx) {
                    const std::string actual = Sha256HexBytes(certCtx->pbCertEncoded, certCtx->cbCertEncoded);
                    CertFreeCertificateContext(certCtx);
                    verified = !actual.empty() && _stricmp(actual.c_str(), cfg.pin.c_str()) == 0;
                }
            }
            WinHttpCloseHandle(probe);
        }
        if (!verified) {
            if (error) *error = "cert_pin_mismatch";
            WinHttpCloseHandle(connect);
            WinHttpCloseHandle(session);
            return false;
        }
    }

    HINTERNET request = WinHttpOpenRequest(connect, method.c_str(), fullPath.c_str(), nullptr,
                                           WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!request) {
        if (error) *error = "winhttp_request_failed";
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        return false;
    }
    if (relaxTls) {
        // 固定模式下：链/主机名由上面的指纹校验替代；insecure 模式：仅用于离线排障。
        DWORD opts = SECURITY_FLAG_IGNORE_UNKNOWN_CA | SECURITY_FLAG_IGNORE_CERT_DATE_INVALID |
                     SECURITY_FLAG_IGNORE_CERT_CN_INVALID | SECURITY_FLAG_IGNORE_CERT_WRONG_USAGE;
        WinHttpSetOption(request, WINHTTP_OPTION_SECURITY_FLAGS, &opts, sizeof(opts));
    }
    if (!cfg.session.empty()) {
        std::wstring header = L"X-Session: " + Widen(cfg.session) + L"\r\n";
        WinHttpAddRequestHeaders(request, header.c_str(), static_cast<DWORD>(-1),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }
    // agent 凭据：会话过期 / 设备被封禁时，pull 与 ack 仍然可用。
    if (!cfg.hwid.empty() && !cfg.secret.empty()) {
        const long long ts = static_cast<long long>(time(nullptr));
        const std::string sig = HmacSha256Hex(cfg.secret, "agent.v1." + cfg.hwid + "." + std::to_string(ts));
        std::wstring header = L"X-Agent-Hwid: " + Widen(cfg.hwid) + L"\r\n" +
                              L"X-Agent-Ts: " + Widen(std::to_string(ts)) + L"\r\n" +
                              L"X-Agent-Sig: " + Widen(sig) + L"\r\n";
        WinHttpAddRequestHeaders(request, header.c_str(), static_cast<DWORD>(-1),
                                 WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
    }
    if (!body.empty()) {
        WinHttpAddRequestHeaders(request, L"Content-Type: application/json\r\n", static_cast<DWORD>(-1),
                                 WINHTTP_ADDREQ_FLAG_ADD);
    }
    Log("request: " + methodStr + " " + Narrow(fullPath));
    BOOL sent = WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                   body.empty() ? nullptr : const_cast<char*>(body.data()),
                                   static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0);
    bool ok = sent && WinHttpReceiveResponse(request, nullptr);
    if (ok && pinned) {
        PCCERT_CONTEXT certCtx = nullptr;
        DWORD ctxSize = sizeof(certCtx);
        if (!WinHttpQueryOption(request, WINHTTP_OPTION_SERVER_CERT_CONTEXT, &certCtx, &ctxSize) || !certCtx) {
            if (error) *error = "cert_query_failed";
            ok = false;
        } else {
            const std::string actual = Sha256HexBytes(certCtx->pbCertEncoded, certCtx->cbCertEncoded);
            CertFreeCertificateContext(certCtx);
            if (actual != cfg.pin) {
                if (error) *error = "cert_pin_mismatch";
                ok = false;
            }
        }
    }
    if (ok) {
        DWORD status = 0;
        DWORD len = sizeof(status);
        WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &status, &len, WINHTTP_NO_HEADER_INDEX);
        if (status >= 400) {
            ok = false;
            if (error) *error = "http_" + std::to_string(status);
            Log("http " + std::to_string(status) + " " + Narrow(fullPath) + " body=" + response->substr(0, 120));
        }
    }
    if (ok) {
        DWORD available = 0;
        do {
            available = 0;
            if (!WinHttpQueryDataAvailable(request, &available)) break;
            if (available == 0) break;
            std::string chunk(available, '\0');
            DWORD read = 0;
            if (!WinHttpReadData(request, chunk.data(), available, &read)) break;
            chunk.resize(read);
            response->append(chunk);
        } while (available > 0);
    }
    WinHttpCloseHandle(request);
    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return ok;
}

}  // namespace

std::string ServerIPv4(const std::string& serverUrl) {
    UrlParts parts;
    if (!ParseUrl(serverUrl, &parts)) return {};
    const std::string host = Narrow(parts.host);
    IN_ADDR addr{};
    if (InetPtonA(AF_INET, host.c_str(), &addr) == 1) return host;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &result) != 0 || !result) return {};
    char buf[64] = {};
    getnameinfo(result->ai_addr, (socklen_t)result->ai_addrlen, buf, sizeof(buf), nullptr, 0, NI_NUMERICHOST);
    freeaddrinfo(result);
    return buf;
}

std::string NormalizeExempt(const std::string& entry) {
    if (entry.empty()) return {};
    std::string v = entry;
    // 去掉 scheme / 路径 / 空白
    const size_t scheme = v.find("://");
    if (scheme != std::string::npos) v = v.substr(scheme + 3);
    const size_t slash = v.find('/');
    std::string cidrSuffix;
    if (slash != std::string::npos) {
        cidrSuffix = v.substr(slash);   // 可能是 /24 这类前缀长度
        v = v.substr(0, slash);
        if (cidrSuffix.size() < 2 || cidrSuffix[0] != '/') cidrSuffix.clear();
    }
    // 去掉端口
    const size_t colon = v.find(':');
    if (colon != std::string::npos) v = v.substr(0, colon);
    if (v.empty()) return {};

    IN_ADDR addr{};
    if (InetPtonA(AF_INET, v.c_str(), &addr) == 1) {
        return v + cidrSuffix;
    }
    // 主机名：解析成第一个 IPv4
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* result = nullptr;
    if (getaddrinfo(v.c_str(), nullptr, &hints, &result) != 0 || !result) return {};
    char buf[64] = {};
    getnameinfo(result->ai_addr, (socklen_t)result->ai_addrlen, buf, sizeof(buf), nullptr, 0, NI_NUMERICHOST);
    freeaddrinfo(result);
    return buf[0] ? std::string(buf) : std::string();
}

bool LoadConfig(AgentConfig* cfg, std::string* error) {
    std::string ini;
    std::string raw;
    if (!ReadTextFile(ConfigPath(), raw) || raw.empty()) {
        if (error) *error = "config_missing";
        return false;
    }
    // 新格式是 DPAPI 密文；旧版明文 ini 仍然读得进来（升级兼容）。
    if (!UnprotectBlob(raw, &ini)) ini = raw;
    cfg->server = IniGet(ini, "server");
    cfg->session = IniGet(ini, "session");
    cfg->secret = IniGet(ini, "secret");
    cfg->hwid = IniGet(ini, "hwid");
    cfg->fallbackPort = atoi(IniGet(ini, "port", "18080").c_str());
    cfg->divert = IniGet(ini, "divert", "0") == "1";
    cfg->insecureTls = IniGet(ini, "insecure", "0") == "1";
    cfg->pin = IniGet(ini, "pin");
    if (cfg->hwid.empty()) cfg->hwid = CollectHwid();
    if (cfg->server.empty()) {
        if (error) *error = "config_incomplete";
        return false;
    }
    return true;
}

bool SaveConfig(const AgentConfig& cfg) {
    std::string ini;
    IniSet(ini, "server", cfg.server);
    IniSet(ini, "session", cfg.session);
    IniSet(ini, "secret", cfg.secret);
    IniSet(ini, "hwid", cfg.hwid);
    IniSet(ini, "port", std::to_string(cfg.fallbackPort));
    IniSet(ini, "divert", cfg.divert ? "1" : "0");
    IniSet(ini, "insecure", cfg.insecureTls ? "1" : "0");
    IniSet(ini, "pin", cfg.pin);
    // 配置文件里有 k3 与会话，落盘前用 DPAPI 封装，明文不落地。
    std::string sealedBlob;
    if (!ProtectBlob(ini, &sealedBlob)) return false;
    HANDLE f = CreateFileW(ConfigPath().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(f, sealedBlob.data(), static_cast<DWORD>(sealedBlob.size()), &written, nullptr) != FALSE;
    CloseHandle(f);
    return ok;
}

bool PullDirectives(const AgentConfig& cfg, std::vector<Directive>* out, std::string* error) {
    AGENT_VMP_VIRT("pull");
    std::string response;
    if (!HttpRequest(cfg, L"POST", "/v1/punish/pull", "{}", &response, error)) return false;
    // 服务端返回的是信封：{"v":1,"ts":..,"nonce":"..","body":{...},"sig":".."}
    // 需要按原始字节校验签名，因此这里手工切出 body 子串。
    const std::string marker = "\"body\":";
    const size_t pos = response.find(marker);
    if (pos == std::string::npos) {
        if (error) *error = "bad_envelope";
        return false;
    }
    size_t start = pos + marker.size();
    while (start < response.size() && (response[start] == ' ' || response[start] == '\n')) ++start;
    int depth = 0;
    size_t i = start;
    bool inString = false;
    for (; i < response.size(); ++i) {
        const char c = response[i];
        if (inString) {
            if (c == '\\') { ++i; continue; }
            if (c == '"') inString = false;
            continue;
        }
        if (c == '"') { inString = true; continue; }
        if (c == '{' || c == '[') ++depth;
        else if (c == '}' || c == ']') {
            --depth;
            if (depth == 0) { ++i; break; }
        }
    }
    if (depth != 0) {
        if (error) *error = "unbalanced_body";
        return false;
    }
    const std::string body = response.substr(start, i - start);

    // 校验签名：重建签名材料
    const Json env = Json::Parse(response);
    const std::string sig = env["sig"].str();
    const std::string nonce = env["nonce"].str();
    const long long ts = env["ts"].integer();
    const std::string material = "v" + std::to_string(static_cast<int>(env["v"].integer(1))) + "." +
                                 std::to_string(ts) + "." + nonce + "." + body;
    const std::string want = HmacSha256Hex(cfg.secret, material);
    unsigned diff = 0;
    if (want.size() != sig.size()) {
        if (error) *error = "bad_signature";
        return false;
    }
    for (size_t k = 0; k < want.size(); ++k) diff |= static_cast<unsigned>(want[k] ^ sig[k]);
    if (diff != 0) {
        if (error) *error = "bad_signature";
        return false;
    }

    const Json payload = Json::Parse(body);
    for (const Json& item : payload["directives"].items()) {
        Directive d;
        d.kind = item["kind"].str();
        if (d.kind == "release") {
            d.punishId = item["punish_id"].str();
            out->push_back(d);
            continue;
        }
        if (d.kind != "blackhole") continue;
        d.punishId = item["punish_id"].str();
        d.mode = item["mode"].str("hang");
        d.port = static_cast<int>(item["port"].integer());
        d.note = item["note"].str();
        d.expireAt = item["expire_at"].integer();
        const Json& scope = item["scope"];
        d.wininet = scope["wininet"].boolean(true);
        d.winhttp = scope["winhttp"].boolean(true);
        d.env = scope["env"].boolean(true);
        d.pac = scope["pac"].boolean(true);
        d.divert = scope["divert"].boolean(false);
        d.dns = scope["dns"].boolean(false);
        const Json& persist = item["persist"];
        d.task = persist["task"].boolean(true);
        d.runkey = persist["runkey"].boolean(true);
        d.service = persist["service"].boolean(false);
        d.watchdog = persist["watchdog"].boolean(true);
        // 服务端下发的豁免清单：IP 或 CIDR，用于 L2 全流量过滤。
        for (const Json& e : item["exempt"].items()) {
            const std::string v = e.str();
            if (!v.empty()) d.exempt.push_back(v);
        }
        out->push_back(d);
    }
    return true;
}

bool PostAck(const AgentConfig& cfg, const std::string& punishId, const std::string& detail) {
    AGENT_VMP_VIRT("post_ack");
    // 回执用 k3 签名：body 固定形状，避免客户端随意伪造
    const std::string body = "{\"punish_id\":\"" + punishId + "\",\"detail\":\"" + detail + "\"}";
    const long long ts = static_cast<long long>(time(nullptr));
    const std::string nonce = RandomHex(16);
    const std::string material = "v1." + std::to_string(ts) + "." + nonce + "." + body;
    const std::string sig = HmacSha256Hex(cfg.secret, material);
    const std::string envelope = "{\"v\":1,\"ts\":" + std::to_string(ts) + ",\"nonce\":\"" + nonce +
                                 "\",\"body\":" + body + ",\"sig\":\"" + sig + "\"}";
    std::string response;
    std::string error;
    return HttpRequest(cfg, L"POST", "/v1/punish/ack", envelope, &response, &error);
}

}  // namespace bh
