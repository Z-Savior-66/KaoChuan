// P10 黑洞代理：只接不谈。监听 127.0.0.1，accept 之后不建上游连接、不回一个字节。
#pragma once

#include <winsock2.h>
#include <ws2tcpip.h>

#include <atomic>
#include <string>
#include <thread>

namespace bh {

enum class SinkMode { Hang, Rst, Empty, Drip };

SinkMode ParseSinkMode(const std::string& s);

class SinkProxy {
public:
    SinkProxy() = default;
    ~SinkProxy();
    SinkProxy(const SinkProxy&) = delete;
    SinkProxy& operator=(const SinkProxy&) = delete;

    bool Start(unsigned short port, SinkMode mode, const std::string& pacBody, int maxClients = 512);
    void Stop();
    bool Running() const { return running_.load(); }
    unsigned short Port() const { return port_; }
    // 端口被占用时顺延重试，返回最终端口（0 = 失败）。
    unsigned short StartWithFallback(unsigned short firstPort, SinkMode mode,
                                     const std::string& pacBody, int tries = 8);

private:
    void AcceptLoop(SOCKET listener);
    void HandleClient(SOCKET c);
    void ServePac(SOCKET c);
    void DropConnection(SOCKET c);
    void HangConnection(SOCKET c);
    void DripConnection(SOCKET c);

    std::atomic<bool> running_{false};
    unsigned short port_ = 0;
    SinkMode mode_ = SinkMode::Hang;
    std::string pac_;
    SOCKET listen_ = INVALID_SOCKET;
    SOCKET listen6_ = INVALID_SOCKET;   // ::1：解析到 IPv6 环回的程序也要挂住，不能"连接被拒"
    std::thread thread_;
    std::thread thread6_;
    std::atomic<int> clients_{0};
    int maxClients_ = 512;
};

}  // namespace bh
