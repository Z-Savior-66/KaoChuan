#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef SECURITY_WIN32
#define SECURITY_WIN32
#endif

#if !defined(_WINSOCK2API_) && !defined(_WINSOCKAPI_)
#include <winsock2.h>
#include <ws2tcpip.h>
#endif
#include <windows.h>
#include <security.h>
#include <schannel.h>
#include <wincrypt.h>
#include <bcrypt.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "secur32.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "bcrypt.lib")

namespace pinned_http {

struct Response {
    bool ok = false;
    unsigned long status = 0;
    std::string body;
    std::string error;
};

using StreamCallback = bool (*)(unsigned long status, const char* data, size_t len,
                                unsigned long long received, unsigned long long respTotal, void* ctx);

namespace detail {

inline std::string Sha256Hex(const void* data, size_t len) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0))) {
        return {};
    }
    unsigned char digest[32] = {};
    const bool ok = BCRYPT_SUCCESS(BCryptHash(
        alg, nullptr, 0,
        const_cast<PUCHAR>(reinterpret_cast<const unsigned char*>(data)),
        static_cast<ULONG>(len), digest, sizeof(digest)));
    BCryptCloseAlgorithmProvider(alg, 0);
    if (!ok) return {};
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out(64, '0');
    for (size_t i = 0; i < 32; ++i) {
        out[i * 2] = kHex[digest[i] >> 4];
        out[i * 2 + 1] = kHex[digest[i] & 0x0F];
    }
    return out;
}

inline bool NormalizePinHex(const std::string& pin, std::string* out) {
    if (pin.size() != 64) return false;
    std::string lower(64, '0');
    for (size_t i = 0; i < 64; ++i) {
        const unsigned char c = static_cast<unsigned char>(pin[i]);
        if (c >= '0' && c <= '9') {
            lower[i] = static_cast<char>(c);
        } else if (c >= 'a' && c <= 'f') {
            lower[i] = static_cast<char>(c);
        } else if (c >= 'A' && c <= 'F') {
            lower[i] = static_cast<char>(c - 'A' + 'a');
        } else {
            return false;
        }
    }
    *out = lower;
    return true;
}

inline bool ConstantTimeEqual(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return diff == 0;
}

struct ParsedUrl {
    std::string host;
    std::string port = "443";
    std::string basePath;
    bool isDefaultPort = true;
};

inline bool ParseHttpsUrl(const std::string& url, ParsedUrl* out, std::string* err) {
    constexpr const char* kPrefix = "https://";
    if (url.size() <= 8 || url.compare(0, 8, kPrefix) != 0) {
        if (err) *err = "https_required";
        return false;
    }
    std::string rest = url.substr(8);
    size_t slash = rest.find('/');
    std::string authority = (slash == std::string::npos) ? rest : rest.substr(0, slash);
    out->basePath = (slash == std::string::npos) ? "" : rest.substr(slash);
    while (!out->basePath.empty() && out->basePath.back() == '/') {
        out->basePath.pop_back();
    }
    if (authority.empty()) {
        if (err) *err = "bad_server";
        return false;
    }
    if (authority.front() == '[') {
        size_t close = authority.find(']');
        if (close == std::string::npos) {
            if (err) *err = "bad_server";
            return false;
        }
        out->host = authority.substr(1, close - 1);
        if (close + 1 < authority.size()) {
            if (authority[close + 1] != ':') {
                if (err) *err = "bad_server";
                return false;
            }
            out->port = authority.substr(close + 2);
            out->isDefaultPort = (out->port == "443");
        }
    } else {
        size_t colon = authority.rfind(':');
        if (colon != std::string::npos) {
            out->host = authority.substr(0, colon);
            out->port = authority.substr(colon + 1);
            out->isDefaultPort = (out->port == "443");
        } else {
            out->host = authority;
            out->port = "443";
            out->isDefaultPort = true;
        }
    }
    if (out->host.empty() || out->port.empty()) {
        if (err) *err = "bad_server";
        return false;
    }
    for (unsigned char c : out->port) {
        if (!std::isdigit(c)) {
            if (err) *err = "bad_server";
            return false;
        }
    }
    return true;
}

inline std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

inline bool EnsureWinsock() {
    static const bool ok = []() {
        WSADATA wsa{};
        return WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    }();
    return ok;
}

inline bool SendAll(SOCKET sock, const char* data, size_t len) {
    size_t off = 0;
    while (off < len) {
        const int sent = send(sock, data + off, static_cast<int>(std::min<size_t>(len - off, 65536)), 0);
        if (sent <= 0) return false;
        off += static_cast<size_t>(sent);
    }
    return true;
}

struct SchannelSession {
    SOCKET sock = INVALID_SOCKET;
    CredHandle cred{};
    CtxtHandle ctx{};
    bool hasCred = false;
    bool hasCtx = false;
    SecPkgContext_StreamSizes sizes{};
    std::vector<char> encryptedBuf;
    std::vector<char> plainBuf;
    bool tlsEof = false;

    ~SchannelSession() {
        if (hasCtx) DeleteSecurityContext(&ctx);
        if (hasCred) FreeCredentialsHandle(&cred);
        if (sock != INVALID_SOCKET) closesocket(sock);
    }

    bool connectTcp(const std::string& host, const std::string& port, unsigned long timeoutMs, std::string* err) {
        if (!EnsureWinsock()) {
            if (err) *err = "wsa_init_failed";
            return false;
        }
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        hints.ai_protocol = IPPROTO_TCP;
        addrinfo* res = nullptr;
        if (getaddrinfo(host.c_str(), port.c_str(), &hints, &res) != 0 || !res) {
            if (err) *err = "dns_failed";
            return false;
        }
        for (addrinfo* p = res; p != nullptr; p = p->ai_next) {
            SOCKET s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
            if (s == INVALID_SOCKET) continue;
            DWORD tv = timeoutMs;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
            if (connect(s, p->ai_addr, static_cast<int>(p->ai_addrlen)) == 0) {
                sock = s;
                break;
            }
            closesocket(s);
        }
        freeaddrinfo(res);
        if (sock == INVALID_SOCKET) {
            if (err) *err = "connect_failed";
            return false;
        }
        return true;
    }

    bool handshakeAndPin(const std::string& host, const std::string& expectedPinHex, std::string* err) {
        SCHANNEL_CRED sc{};
        sc.dwVersion = SCHANNEL_CRED_VERSION;
        sc.dwFlags = SCH_CRED_NO_DEFAULT_CREDS | SCH_CRED_MANUAL_CRED_VALIDATION | SCH_USE_STRONG_CRYPTO;

        TimeStamp expiry{};
        SECURITY_STATUS st = AcquireCredentialsHandleW(
            nullptr, const_cast<LPWSTR>(UNISP_NAME_W), SECPKG_CRED_OUTBOUND,
            nullptr, &sc, nullptr, nullptr, &cred, &expiry);
        if (st != SEC_E_OK) {
            if (err) *err = "tls_cred_failed";
            return false;
        }
        hasCred = true;

        std::wstring hostW = Utf8ToWide(host);
        DWORD reqFlags = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY |
                         ISC_REQ_EXTENDED_ERROR | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM |
                         ISC_REQ_MANUAL_CRED_VALIDATION;
        DWORD outFlags = 0;

        SecBuffer outBuf{0, SECBUFFER_TOKEN, nullptr};
        SecBufferDesc outDesc{SECBUFFER_VERSION, 1, &outBuf};
        st = InitializeSecurityContextW(
            &cred, nullptr, const_cast<LPWSTR>(hostW.c_str()), reqFlags, 0, 0,
            nullptr, 0, &ctx, &outDesc, &outFlags, &expiry);
        if (st != SEC_I_CONTINUE_NEEDED) {
            if (outBuf.pvBuffer) FreeContextBuffer(outBuf.pvBuffer);
            if (err) *err = "tls_init_failed";
            return false;
        }
        hasCtx = true;
        if (outBuf.cbBuffer > 0 && outBuf.pvBuffer) {
            const bool sent = SendAll(sock, static_cast<const char*>(outBuf.pvBuffer), outBuf.cbBuffer);
            FreeContextBuffer(outBuf.pvBuffer);
            if (!sent) {
                if (err) *err = "tls_send_failed";
                return false;
            }
        }

        std::vector<char> ioBuf;
        ioBuf.reserve(16384);
        char tmp[16384];
        while (st == SEC_I_CONTINUE_NEEDED || st == SEC_E_INCOMPLETE_MESSAGE ||
               st == SEC_I_INCOMPLETE_CREDENTIALS) {
            if (ioBuf.empty() || st == SEC_E_INCOMPLETE_MESSAGE) {
                const int got = recv(sock, tmp, sizeof(tmp), 0);
                if (got <= 0) {
                    if (err) *err = "tls_handshake_recv_failed";
                    return false;
                }
                ioBuf.insert(ioBuf.end(), tmp, tmp + got);
            }

            SecBuffer inBufs[2];
            inBufs[0] = {static_cast<unsigned long>(ioBuf.size()), SECBUFFER_TOKEN, ioBuf.data()};
            inBufs[1] = {0, SECBUFFER_EMPTY, nullptr};
            SecBufferDesc inDesc{SECBUFFER_VERSION, 2, inBufs};

            SecBuffer oBufs[2];
            oBufs[0] = {0, SECBUFFER_TOKEN, nullptr};
            oBufs[1] = {0, SECBUFFER_ALERT, nullptr};
            SecBufferDesc oDesc{SECBUFFER_VERSION, 2, oBufs};

            st = InitializeSecurityContextW(
                &cred, &ctx, const_cast<LPWSTR>(hostW.c_str()), reqFlags, 0, 0,
                &inDesc, 0, nullptr, &oDesc, &outFlags, &expiry);

            if (st == SEC_E_OK || st == SEC_I_CONTINUE_NEEDED ||
                (FAILED(st) && (outFlags & ISC_RET_EXTENDED_ERROR))) {
                if (oBufs[0].cbBuffer > 0 && oBufs[0].pvBuffer) {
                    const bool sent = SendAll(sock, static_cast<const char*>(oBufs[0].pvBuffer), oBufs[0].cbBuffer);
                    FreeContextBuffer(oBufs[0].pvBuffer);
                    oBufs[0].pvBuffer = nullptr;
                    if (!sent) {
                        if (oBufs[1].pvBuffer) FreeContextBuffer(oBufs[1].pvBuffer);
                        if (err) *err = "tls_send_failed";
                        return false;
                    }
                }
            }
            if (oBufs[0].pvBuffer) FreeContextBuffer(oBufs[0].pvBuffer);
            if (oBufs[1].pvBuffer) FreeContextBuffer(oBufs[1].pvBuffer);

            if (st == SEC_E_INCOMPLETE_MESSAGE) continue;

            if (st == SEC_E_OK || st == SEC_I_CONTINUE_NEEDED) {
                if (inBufs[1].BufferType == SECBUFFER_EXTRA && inBufs[1].cbBuffer > 0) {
                    const size_t extra = inBufs[1].cbBuffer;
                    const size_t consumed = ioBuf.size() - extra;
                    ioBuf.erase(ioBuf.begin(), ioBuf.begin() + static_cast<std::ptrdiff_t>(consumed));
                } else {
                    ioBuf.clear();
                }
                if (st == SEC_E_OK) break;
                continue;
            }

            if (err) *err = "tls_handshake_failed";
            return false;
        }

        // 握手完成后立即比对服务端证书 SHA-256 指纹，不通过直接失败封闭，不发送 HTTP 载荷。
        PCCERT_CONTEXT remoteCert = nullptr;
        if (QueryContextAttributesW(&ctx, SECPKG_ATTR_REMOTE_CERT_CONTEXT, &remoteCert) != SEC_E_OK ||
            !remoteCert || !remoteCert->pbCertEncoded || remoteCert->cbCertEncoded == 0) {
            if (remoteCert) CertFreeCertificateContext(remoteCert);
            if (err) *err = "cert_missing";
            return false;
        }
        const std::string actualPin = Sha256Hex(remoteCert->pbCertEncoded, remoteCert->cbCertEncoded);
        CertFreeCertificateContext(remoteCert);
        if (actualPin.size() != 64 || !ConstantTimeEqual(actualPin, expectedPinHex)) {
            if (err) *err = "pin_mismatch";
            return false;
        }

        if (QueryContextAttributesW(&ctx, SECPKG_ATTR_STREAM_SIZES, &sizes) != SEC_E_OK) {
            if (err) *err = "tls_sizes_failed";
            return false;
        }

        if (!ioBuf.empty()) {
            encryptedBuf.insert(encryptedBuf.end(), ioBuf.begin(), ioBuf.end());
        }
        return true;
    }

    bool writeTls(const char* data, size_t len, std::string* err) {
        size_t off = 0;
        const size_t maxMsg = sizes.cbMaximumMessage > 0 ? sizes.cbMaximumMessage : 16384;
        std::vector<char> frame(sizes.cbHeader + maxMsg + sizes.cbTrailer);
        while (off < len) {
            const size_t chunk = std::min<size_t>(len - off, maxMsg);
            std::memcpy(frame.data() + sizes.cbHeader, data + off, chunk);

            SecBuffer bufs[4];
            bufs[0] = {sizes.cbHeader, SECBUFFER_STREAM_HEADER, frame.data()};
            bufs[1] = {static_cast<unsigned long>(chunk), SECBUFFER_DATA, frame.data() + sizes.cbHeader};
            bufs[2] = {sizes.cbTrailer, SECBUFFER_STREAM_TRAILER, frame.data() + sizes.cbHeader + chunk};
            bufs[3] = {0, SECBUFFER_EMPTY, nullptr};
            SecBufferDesc desc{SECBUFFER_VERSION, 4, bufs};

            if (EncryptMessage(&ctx, 0, &desc, 0) != SEC_E_OK) {
                if (err) *err = "tls_encrypt_failed";
                return false;
            }
            const size_t total = static_cast<size_t>(bufs[0].cbBuffer) + bufs[1].cbBuffer + bufs[2].cbBuffer;
            if (!SendAll(sock, frame.data(), total)) {
                if (err) *err = "send_failed";
                return false;
            }
            off += chunk;
        }
        return true;
    }

    // 读取并解密更多明文到 plainBuf；返回 1=读到新数据，0=正常 EOF，-1=错误。
    int pumpPlaintext(std::string* err) {
        if (tlsEof) return 0;
        char netTmp[16384];
        for (;;) {
            if (!encryptedBuf.empty()) {
                SecBuffer bufs[4];
                bufs[0] = {static_cast<unsigned long>(encryptedBuf.size()), SECBUFFER_DATA, encryptedBuf.data()};
                bufs[1] = {0, SECBUFFER_EMPTY, nullptr};
                bufs[2] = {0, SECBUFFER_EMPTY, nullptr};
                bufs[3] = {0, SECBUFFER_EMPTY, nullptr};
                SecBufferDesc desc{SECBUFFER_VERSION, 4, bufs};

                const SECURITY_STATUS st = DecryptMessage(&ctx, &desc, 0, nullptr);
                if (st == SEC_E_OK || st == SEC_I_CONTEXT_EXPIRED || st == SEC_I_RENEGOTIATE) {
                    const char* dataPtr = nullptr;
                    size_t dataLen = 0;
                    const char* extraPtr = nullptr;
                    size_t extraLen = 0;
                    for (int i = 0; i < 4; ++i) {
                        if (bufs[i].BufferType == SECBUFFER_DATA && bufs[i].cbBuffer > 0) {
                            dataPtr = static_cast<const char*>(bufs[i].pvBuffer);
                            dataLen = bufs[i].cbBuffer;
                        } else if (bufs[i].BufferType == SECBUFFER_EXTRA && bufs[i].cbBuffer > 0) {
                            extraPtr = static_cast<const char*>(bufs[i].pvBuffer);
                            extraLen = bufs[i].cbBuffer;
                        }
                    }
                    if (dataPtr && dataLen > 0) {
                        plainBuf.insert(plainBuf.end(), dataPtr, dataPtr + dataLen);
                    }
                    if (extraPtr && extraLen > 0) {
                        std::vector<char> remaining(extraPtr, extraPtr + extraLen);
                        encryptedBuf.swap(remaining);
                    } else {
                        encryptedBuf.clear();
                    }
                    if (st == SEC_I_CONTEXT_EXPIRED) {
                        tlsEof = true;
                        return plainBuf.empty() ? 0 : 1;
                    }
                    if (st == SEC_I_RENEGOTIATE) {
                        if (err) *err = "tls_renegotiate_unsupported";
                        return -1;
                    }
                    if (!plainBuf.empty()) return 1;
                    continue;
                }
                if (st != SEC_E_INCOMPLETE_MESSAGE) {
                    if (err) *err = "tls_decrypt_failed";
                    return -1;
                }
            }

            const int got = recv(sock, netTmp, sizeof(netTmp), 0);
            if (got == 0) {
                tlsEof = true;
                return 0;
            }
            if (got < 0) {
                if (err) *err = "recv_failed";
                return -1;
            }
            encryptedBuf.insert(encryptedBuf.end(), netTmp, netTmp + got);
        }
    }
};

inline std::string ToLowerHeaderKey(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

inline std::string TrimOws(std::string s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

inline bool ExecuteRequest(const std::string& server, const std::string& method, const std::string& path,
                           const std::string& pin, const std::string& session,
                           const std::string& vendor, const std::string& token,
                           const std::string& body, bool hasRange, unsigned long long rangeStart,
                           unsigned long timeoutMs, bool streamMode,
                           StreamCallback cb, void* cbCtx, Response* out) {
    std::string normPin;
    if (!NormalizePinHex(pin, &normPin)) {
        out->error = "invalid_pin";
        return false;
    }
    ParsedUrl url;
    if (!ParseHttpsUrl(server, &url, &out->error)) {
        return false;
    }

    SchannelSession tls;
    if (!tls.connectTcp(url.host, url.port, timeoutMs, &out->error)) return false;
    if (!tls.handshakeAndPin(url.host, normPin, &out->error)) return false;

    std::string reqPath = url.basePath;
    if (path.empty()) {
        if (reqPath.empty()) reqPath = "/";
    } else if (path.front() == '/') {
        reqPath += path;
    } else {
        reqPath += "/";
        reqPath += path;
    }

    std::string hostHeader = url.host;
    if (!url.isDefaultPort) hostHeader += ":" + url.port;

    std::string req;
    req.reserve(256 + body.size());
    req += method + " " + reqPath + " HTTP/1.1\r\n";
    req += "Host: " + hostHeader + "\r\n";
    req += "User-Agent: ApotheosisPinnedTLS/1.0\r\n";
    req += "Accept-Encoding: identity\r\n";
    req += "Connection: close\r\n";
    if (!session.empty()) req += "X-Session: " + session + "\r\n";
    if (!vendor.empty()) req += "X-Vendor-ID: " + vendor + "\r\n";
    if (!token.empty()) req += "X-Vendor-Token: " + token + "\r\n";
    if (hasRange && rangeStart > 0) req += "Range: bytes=" + std::to_string(rangeStart) + "-\r\n";
    if (!body.empty()) {
        req += "Content-Type: application/json\r\n";
        req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    }
    req += "\r\n";
    if (!body.empty()) req.append(body.data(), body.size());

    if (!tls.writeTls(req.data(), req.size(), &out->error)) return false;

    // 读取响应头（以 \r\n\r\n 结束）
    size_t headerEnd = std::string::npos;
    for (;;) {
        if (tls.plainBuf.size() >= 4) {
            for (size_t i = 0; i + 3 < tls.plainBuf.size(); ++i) {
                if (tls.plainBuf[i] == '\r' && tls.plainBuf[i + 1] == '\n' &&
                    tls.plainBuf[i + 2] == '\r' && tls.plainBuf[i + 3] == '\n') {
                    headerEnd = i;
                    break;
                }
            }
            if (headerEnd != std::string::npos) break;
        }
        if (tls.plainBuf.size() > 65536) {
            out->error = "header_too_large";
            return false;
        }
        const int pr = tls.pumpPlaintext(&out->error);
        if (pr <= 0) {
            if (out->error.empty()) out->error = "empty_response";
            return false;
        }
    }

    const std::string headerBlock(tls.plainBuf.data(), headerEnd);
    tls.plainBuf.erase(tls.plainBuf.begin(), tls.plainBuf.begin() + static_cast<std::ptrdiff_t>(headerEnd + 4));

    // 解析状态行与响应头
    size_t lineEnd = headerBlock.find("\r\n");
    const std::string statusLine = (lineEnd == std::string::npos) ? headerBlock : headerBlock.substr(0, lineEnd);
    const size_t sp1 = statusLine.find(' ');
    if (sp1 == std::string::npos) {
        out->error = "bad_status_line";
        return false;
    }
    size_t codeStart = sp1 + 1;
    while (codeStart < statusLine.size() && statusLine[codeStart] == ' ') ++codeStart;
    unsigned long status = 0;
    size_t digits = 0;
    while (codeStart + digits < statusLine.size() &&
           std::isdigit(static_cast<unsigned char>(statusLine[codeStart + digits])) && digits < 3) {
        status = status * 10 + static_cast<unsigned long>(statusLine[codeStart + digits] - '0');
        ++digits;
    }
    if (digits != 3) {
        out->error = "bad_status_code";
        return false;
    }
    out->status = status;

    bool hasContentLength = false;
    unsigned long long contentLength = 0;
    bool isChunked = false;
    if (lineEnd != std::string::npos) {
        size_t pos = lineEnd + 2;
        while (pos < headerBlock.size()) {
            size_t next = headerBlock.find("\r\n", pos);
            const std::string line = (next == std::string::npos)
                                         ? headerBlock.substr(pos)
                                         : headerBlock.substr(pos, next - pos);
            const size_t colon = line.find(':');
            if (colon != std::string::npos) {
                const std::string k = ToLowerHeaderKey(TrimOws(line.substr(0, colon)));
                const std::string v = TrimOws(line.substr(colon + 1));
                if (k == "content-length") {
                    char* endPtr = nullptr;
                    const unsigned long long parsed = std::strtoull(v.c_str(), &endPtr, 10);
                    if (endPtr && *endPtr == '\0') {
                        hasContentLength = true;
                        contentLength = parsed;
                    }
                } else if (k == "transfer-encoding") {
                    if (ToLowerHeaderKey(v).find("chunked") != std::string::npos) {
                        isChunked = true;
                    }
                }
            }
            if (next == std::string::npos) break;
            pos = next + 2;
        }
    }

    if (streamMode && status != 200 && status != 206) {
        out->error = "http_" + std::to_string(status);
        return false;
    }

    unsigned long long received = 0;
    auto emitData = [&](const char* data, size_t len) -> bool {
        if (len == 0) return true;
        received += len;
        if (streamMode) {
            if (cb && !cb(status, data, len, received, hasContentLength ? contentLength : 0ULL, cbCtx)) {
                out->error = "write_aborted";
                return false;
            }
        } else {
            out->body.append(data, len);
        }
        return true;
    };

    if (method == "HEAD" || status == 204 || status == 304) {
        // 无响应体
    } else if (isChunked) {
        std::string buf(tls.plainBuf.begin(), tls.plainBuf.end());
        tls.plainBuf.clear();
        auto ensureBytes = [&](size_t need) -> bool {
            while (buf.size() < need) {
                const int pr = tls.pumpPlaintext(&out->error);
                if (pr <= 0) return false;
                buf.append(tls.plainBuf.data(), tls.plainBuf.size());
                tls.plainBuf.clear();
            }
            return true;
        };
        for (;;) {
            size_t crlf = std::string::npos;
            for (;;) {
                crlf = buf.find("\r\n");
                if (crlf != std::string::npos) break;
                const int pr = tls.pumpPlaintext(&out->error);
                if (pr <= 0) {
                    if (out->error.empty()) out->error = "truncated_chunk";
                    return false;
                }
                buf.append(tls.plainBuf.data(), tls.plainBuf.size());
                tls.plainBuf.clear();
            }
            std::string sizeStr = buf.substr(0, crlf);
            const size_t semi = sizeStr.find(';');
            if (semi != std::string::npos) sizeStr.resize(semi);
            sizeStr = TrimOws(sizeStr);
            char* endPtr = nullptr;
            const unsigned long long chunkLen = std::strtoull(sizeStr.c_str(), &endPtr, 16);
            if (!endPtr || *endPtr != '\0') {
                out->error = "bad_chunk_size";
                return false;
            }
            buf.erase(0, crlf + 2);
            if (chunkLen == 0) break;
            if (!ensureBytes(static_cast<size_t>(chunkLen) + 2)) {
                if (out->error.empty()) out->error = "truncated_chunk";
                return false;
            }
            if (!emitData(buf.data(), static_cast<size_t>(chunkLen))) return false;
            buf.erase(0, static_cast<size_t>(chunkLen) + 2);
        }
    } else if (hasContentLength) {
        while (received < contentLength) {
            if (!tls.plainBuf.empty()) {
                const size_t take = static_cast<size_t>(
                    std::min<unsigned long long>(tls.plainBuf.size(), contentLength - received));
                if (!emitData(tls.plainBuf.data(), take)) return false;
                tls.plainBuf.erase(tls.plainBuf.begin(), tls.plainBuf.begin() + static_cast<std::ptrdiff_t>(take));
                continue;
            }
            const int pr = tls.pumpPlaintext(&out->error);
            if (pr < 0) return false;
            if (pr == 0) break;
        }
        if (received < contentLength) {
            out->error = "truncated_body";
            return false;
        }
    } else {
        for (;;) {
            if (!tls.plainBuf.empty()) {
                if (!emitData(tls.plainBuf.data(), tls.plainBuf.size())) return false;
                tls.plainBuf.clear();
            }
            const int pr = tls.pumpPlaintext(&out->error);
            if (pr < 0) return false;
            if (pr == 0) break;
        }
    }

    out->ok = streamMode ? (status == 200 || status == 206) : (status == 200);
    if (!out->ok && out->error.empty()) {
        out->error = "http_" + std::to_string(status);
    }
    return out->ok;
}

}  // namespace detail

inline Response Call(const std::string& server, const std::string& method, const std::string& path,
                     const std::string& pin, const std::string& session,
                     const std::string& vendor, const std::string& token,
                     const std::string& body) {
    Response r;
    detail::ExecuteRequest(server, method, path, pin, session, vendor, token, body,
                           false, 0, 15000, false, nullptr, nullptr, &r);
    return r;
}

inline Response StreamGet(const std::string& server, const std::string& path,
                          const std::string& pin, const std::string& session,
                          unsigned long long rangeStart, unsigned long timeoutMs,
                          StreamCallback cb, void* ctx) {
    Response r;
    detail::ExecuteRequest(server, "GET", path, pin, session, "", "", "",
                           rangeStart > 0, rangeStart, timeoutMs > 0 ? timeoutMs : 30000,
                           true, cb, ctx, &r);
    return r;
}

}  // namespace pinned_http
