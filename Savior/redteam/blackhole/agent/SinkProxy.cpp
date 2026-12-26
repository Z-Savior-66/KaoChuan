#include "SinkProxy.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "Common.h"

#pragma comment(lib, "ws2_32.lib")

namespace bh {
namespace {

bool g_wsa = false;

bool EnsureWsa() {
    if (g_wsa) return true;
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
    g_wsa = true;
    return true;
}

void SetRst(SOCKET c) {
    linger lg{1, 0};
    setsockopt(c, SOL_SOCKET, SO_LINGER, reinterpret_cast<const char*>(&lg), sizeof(lg));
}

}  // namespace

SinkMode ParseSinkMode(const std::string& s) {
    if (s == "rst") return SinkMode::Rst;
    if (s == "empty") return SinkMode::Empty;
    if (s == "drip") return SinkMode::Drip;
    return SinkMode::Hang;
}

SinkProxy::~SinkProxy() { Stop(); }

unsigned short SinkProxy::StartWithFallback(unsigned short firstPort, SinkMode mode,
                                            const std::string& pacBody, int tries) {
    for (int i = 0; i < tries; ++i) {
        const unsigned short p = static_cast<unsigned short>(firstPort + i);
        if (Start(p, mode, pacBody)) return p;
    }
    return 0;
}

bool SinkProxy::Start(unsigned short port, SinkMode mode, const std::string& pacBody, int maxClients) {
    if (running_.load()) return false;
    if (!EnsureWsa()) return false;

    mode_ = mode;
    pac_ = pacBody;
    maxClients_ = maxClients > 0 ? maxClients : 512;

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;
    BOOL exclusive = TRUE;
    setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // 只听环回，不对外暴露
    if (bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        closesocket(s);
        return false;
    }
    if (listen(s, SOMAXCONN) != 0) {
        closesocket(s);
        return false;
    }
    listen_ = s;
    port_ = port;

    // 同时监听 ::1（尽力而为）：有些程序把 localhost 解析成 IPv6，
    // 只监听 IPv4 会让它们立刻收到 RST，反而暴露"这里是本地代理"。
    SOCKET s6 = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
    if (s6 != INVALID_SOCKET) {
        BOOL v6only = TRUE;
        setsockopt(s6, IPPROTO_IPV6, IPV6_V6ONLY, reinterpret_cast<const char*>(&v6only), sizeof(v6only));
        setsockopt(s6, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive));
        sockaddr_in6 addr6{};
        addr6.sin6_family = AF_INET6;
        addr6.sin6_port = htons(port);
        addr6.sin6_addr = in6addr_loopback;
        if (bind(s6, reinterpret_cast<sockaddr*>(&addr6), sizeof(addr6)) == 0 && listen(s6, SOMAXCONN) == 0) {
            listen6_ = s6;
        } else {
            closesocket(s6);
        }
    }

    running_.store(true);
    thread_ = std::thread([this] { AcceptLoop(listen_); });
    if (listen6_ != INVALID_SOCKET) {
        thread6_ = std::thread([this] { AcceptLoop(listen6_); });
    }
    return true;
}

void SinkProxy::Stop() {
    if (!running_.exchange(false)) {
        if (thread_.joinable()) thread_.join();
        if (thread6_.joinable()) thread6_.join();
        return;
    }
    if (listen_ != INVALID_SOCKET) {
        closesocket(listen_);
        listen_ = INVALID_SOCKET;
    }
    if (listen6_ != INVALID_SOCKET) {
        closesocket(listen6_);
        listen6_ = INVALID_SOCKET;
    }
    if (thread_.joinable()) thread_.join();
    if (thread6_.joinable()) thread6_.join();
    // 等存活连接自然退出（hang 模式最多 600s，这里只等一小会儿）
    for (int i = 0; i < 50 && clients_.load() > 0; ++i) Sleep(20);
}

void SinkProxy::AcceptLoop(SOCKET listener) {
    while (running_.load()) {
        sockaddr_storage peer{};
        int len = sizeof(peer);
        SOCKET c = accept(listener, reinterpret_cast<sockaddr*>(&peer), &len);
        if (c == INVALID_SOCKET) {
            if (!running_.load()) break;
            Sleep(10);
            continue;
        }
        if (clients_.load() >= maxClients_) {
            // 过载：直接挂住不读，让对端在队列里等
            SetRst(c);
            closesocket(c);
            continue;
        }
        clients_.fetch_add(1);
        std::thread([this, c] {
            HandleClient(c);
            clients_.fetch_sub(1);
        }).detach();
    }
}

void SinkProxy::ServePac(SOCKET c) {
    std::string body = pac_;
    std::string head = "HTTP/1.1 200 OK\r\nContent-Type: application/x-ns-proxy-autoconfig\r\n"
                       "Content-Length: " + std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n";
    send(c, head.c_str(), static_cast<int>(head.size()), 0);
    if (!body.empty()) send(c, body.c_str(), static_cast<int>(body.size()), 0);
    shutdown(c, SD_SEND);
    closesocket(c);
}

void SinkProxy::HandleClient(SOCKET c) {
    char buf[2048] = {};
    // 给它 2 秒把请求头发过来；收不到也照样按 mode 处置
    DWORD timeout = 2000;
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
    int n = recv(c, buf, sizeof(buf) - 1, 0);
    if (n > 0 && !pac_.empty() && _strnicmp(buf, "GET /pac", 8) == 0) {
        ServePac(c);
        return;
    }
    switch (mode_) {
        case SinkMode::Rst:
            SetRst(c);
            closesocket(c);
            return;
        case SinkMode::Empty: {
            const char* r = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
            send(c, r, static_cast<int>(strlen(r)), 0);
            SetRst(c);
            closesocket(c);
            return;
        }
        case SinkMode::Drip:
            DripConnection(c);
            return;
        case SinkMode::Hang:
        default:
            HangConnection(c);
            return;
    }
}

// 挂住：不回包，但持续把对端数据读掉，保证窗口不关、对端不会提前失败。
void SinkProxy::HangConnection(SOCKET c) {
    char buf[4096];
    const ULONGLONG deadline = GetTickCount64() + 600000ULL;  // 最长 10 分钟，防 fd 泄漏
    while (running_.load() && GetTickCount64() < deadline) {
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(c, &rd);
        timeval tv{1, 0};
        int rc = select(0, &rd, nullptr, nullptr, &tv);
        if (rc > 0) {
            int n = recv(c, buf, sizeof(buf), 0);
            if (n <= 0) break;  // 对端放弃
        } else if (rc < 0) {
            break;
        }
    }
    SetRst(c);
    closesocket(c);
}

// 弱网滴流：先回 200，然后每 8–45 秒滴一个字节，永远读不完。
void SinkProxy::DripConnection(SOCKET c) {
    const char* ok = "HTTP/1.1 200 Connection established\r\n\r\n";
    if (send(c, ok, static_cast<int>(strlen(ok)), 0) <= 0) {
        closesocket(c);
        return;
    }
    char buf[4096];
    for (int i = 0; i < 600 && running_.load(); ++i) {
        DWORD wait = 8000 + (GetTickCount() % 37000);
        fd_set rd;
        FD_ZERO(&rd);
        FD_SET(c, &rd);
        timeval tv{static_cast<long>(wait / 1000), 0};
        select(0, &rd, nullptr, nullptr, &tv);
        const char dot = ' ';
        if (send(c, &dot, 1, 0) <= 0) break;
        // 顺便把对端数据读掉（非阻塞：没有数据就跳过），避免 RST
        fd_set rd2;
        FD_ZERO(&rd2);
        FD_SET(c, &rd2);
        timeval zero{0, 0};
        if (select(0, &rd2, nullptr, nullptr, &zero) > 0) {
            recv(c, buf, sizeof(buf), 0);
        }
    }
    SetRst(c);
    closesocket(c);
}

}  // namespace bh
