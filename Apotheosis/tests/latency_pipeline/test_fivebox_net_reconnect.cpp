#define WIN32_LEAN_AND_MEAN
#define _WINSOCKAPI_
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "mouse/kmbox_net/kmboxNet.h"
#include "mouse/kmboxNetConnection.h"
#include "mouse/net_keyboard_driver.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

namespace {

uint32_t readU32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

int32_t readI32(const uint8_t* p) {
    return static_cast<int32_t>(readU32(p));
}

long long nowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Faithful in-process UDP simulator of Five Box NetForwarder.cs
class FiveBoxNetMock {
public:
    explicit FiveBoxNetMock(uint32_t expectedUuid) : uuid_(expectedUuid) {
        sock_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        assert(sock_ != INVALID_SOCKET);
        BOOL b = FALSE;
        DWORD bytes = 0;
        WSAIoctl(sock_, SIO_UDP_CONNRESET, &b, sizeof(b), nullptr, 0, &bytes, nullptr, nullptr);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        assert(bind(sock_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        int len = sizeof(addr);
        assert(getsockname(sock_, reinterpret_cast<sockaddr*>(&addr), &len) == 0);
        port_ = ntohs(addr.sin_port);
        worker_ = std::thread([this] { run(); });
    }

    ~FiveBoxNetMock() {
        stop_.store(true);
        if (worker_.joinable()) worker_.join();
        if (sock_ != INVALID_SOCKET) closesocket(sock_);
    }

    unsigned short port() const { return port_; }

    void dropNextNonConnectAcks(int count) {
        dropAcks_.store(count);
    }

    void delayNextAck(int ms) {
        delayAckMs_.store(ms);
    }

    void simulateRestart() {
        std::lock_guard<std::mutex> lock(mtx_);
        hasClient_ = false;
        client_ = {};
        monitorPort_ = 0;
        lastIndex_ = 0;
        lastCommand_ = 0;
        lastNonce_ = 0;
        restarts_++;
    }

    void setPhysical(uint8_t mouseButtons, uint8_t mods, uint8_t key0) {
        std::lock_guard<std::mutex> lock(mtx_);
        physMouse_ = mouseButtons;
        physMods_ = mods;
        physKey0_ = key0;
    }

    int moveCount() const { std::lock_guard<std::mutex> lock(mtx_); return moves_; }
    int totalDx() const { std::lock_guard<std::mutex> lock(mtx_); return sumDx_; }
    int totalDy() const { std::lock_guard<std::mutex> lock(mtx_); return sumDy_; }
    int buttonMask() const { std::lock_guard<std::mutex> lock(mtx_); return lastButtons_; }
    int connectCount() const { std::lock_guard<std::mutex> lock(mtx_); return connects_; }
    int rejectedOversizedKeys() const { std::lock_guard<std::mutex> lock(mtx_); return rejectedKeys_; }
    uint8_t kbdMod() const { std::lock_guard<std::mutex> lock(mtx_); return lastKbdMod_; }
    uint8_t kbdKey0() const { std::lock_guard<std::mutex> lock(mtx_); return lastKbdKeys_[0]; }
    unsigned short activeMonitorPort() const { std::lock_guard<std::mutex> lock(mtx_); return monitorPort_; }

private:
    static bool samePeer(const sockaddr_in& a, const sockaddr_in& b) {
        return a.sin_addr.s_addr == b.sin_addr.s_addr && a.sin_port == b.sin_port;
    }

    struct DelayedAck {
        std::array<uint8_t, 16> hdr{};
        sockaddr_in target{};
        long long sendAtMs = 0;
    };

    void run() {
        long long nextMonitorMs = 0;
        std::vector<DelayedAck> delayed;
        while (!stop_.load()) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(sock_, &rfds);
            timeval tv{0, 4000};
            if (select(0, &rfds, nullptr, nullptr, &tv) > 0) {
                for (int burst = 0; burst < 64; ++burst) {
                    u_long avail = 0;
                    if (ioctlsocket(sock_, FIONREAD, &avail) != 0 || avail == 0)
                        break;
                    uint8_t buf[1500]{};
                    sockaddr_in src{};
                    int srcLen = sizeof(src);
                    const int n = recvfrom(sock_, reinterpret_cast<char*>(buf), sizeof(buf), 0,
                                           reinterpret_cast<sockaddr*>(&src), &srcLen);
                    if (n <= 0) break;
                    bool replyNow = false;
                    int delayMs = 0;
                    if (handlePacket(buf, n, src, nowMs())) {
                        const uint32_t command = readU32(buf + 12);
                        if (command != cmd_connect && dropAcks_.load() > 0) {
                            dropAcks_.fetch_sub(1);
                        } else {
                            delayMs = delayAckMs_.exchange(0);
                            if (delayMs > 0) {
                                DelayedAck item;
                                std::memcpy(item.hdr.data(), buf, 16);
                                item.target = src;
                                item.sendAtMs = nowMs() + delayMs;
                                delayed.push_back(item);
                            } else {
                                replyNow = true;
                            }
                        }
                    }
                    if (replyNow) {
                        sendto(sock_, reinterpret_cast<const char*>(buf), 16, 0,
                               reinterpret_cast<const sockaddr*>(&src), sizeof(src));
                    }
                }
            }

            const long long now = nowMs();
            for (auto it = delayed.begin(); it != delayed.end();) {
                if (now >= it->sendAtMs) {
                    sendto(sock_, reinterpret_cast<const char*>(it->hdr.data()), 16, 0,
                           reinterpret_cast<const sockaddr*>(&it->target), sizeof(it->target));
                    it = delayed.erase(it);
                } else {
                    ++it;
                }
            }

            if (now >= nextMonitorMs) {
                nextMonitorMs = now + 8;
                sockaddr_in monTarget{};
                uint8_t report[20]{};
                bool sendReport = false;
                {
                    std::lock_guard<std::mutex> lock(mtx_);
                    if (hasClient_ && monitorPort_ != 0) {
                        monTarget = client_;
                        monTarget.sin_port = htons(monitorPort_);
                        report[0] = 1;
                        report[1] = physMouse_;
                        report[8] = 2;
                        report[9] = physMods_;
                        report[10] = physKey0_;
                        sendReport = true;
                    }
                }
                if (sendReport) {
                    sendto(sock_, reinterpret_cast<const char*>(report), sizeof(report), 0,
                           reinterpret_cast<const sockaddr*>(&monTarget), sizeof(monTarget));
                }
            }
        }
    }

    bool handlePacket(const uint8_t* pkt, int len, const sockaddr_in& src, long long now) {
        if (len < 16 || readU32(pkt) != uuid_) return false;
        const uint32_t nonce = readU32(pkt + 4);
        const uint32_t number = readU32(pkt + 8);
        const uint32_t command = readU32(pkt + 12);
        std::lock_guard<std::mutex> lock(mtx_);
        if (command == cmd_connect) {
            if (len != 16) return false;
            if (hasClient_ && !samePeer(client_, src) && (now - lastActivityMs_ < 3000)) {
                return false; // Five Box 3000ms anti-hijack lockout
            }
            if (hasClient_ && samePeer(client_, src) && lastCommand_ == cmd_connect &&
                number == lastIndex_ && nonce == lastNonce_) {
                return true;
            }
            hasClient_ = true;
            client_ = src;
            monitorPort_ = 0;
            connects_++;
        } else {
            if (!hasClient_ || !samePeer(client_, src)) return false;
            if (number == lastIndex_)
                return nonce == lastNonce_ && command == lastCommand_;
            if (static_cast<int32_t>(number - lastIndex_) <= 0)
                return false;
            if (command == cmd_monitor && len == 16 && (nonce == 0 || (nonce >> 16) == 0xAA55)) {
                monitorPort_ = static_cast<unsigned short>(nonce & 0xFFFF);
            } else if (command == cmd_keyboard_all && len == 28) {
                uint8_t mod = pkt[16];
                std::array<uint8_t, 6> keys{};
                size_t cnt = 0;
                for (int i = 18; i < len; ++i) {
                    uint8_t k = pkt[i];
                    if (k == 0) continue;
                    if (k < 4 || cnt == 6) {
                        rejectedKeys_++;
                        return false;
                    }
                    keys[cnt++] = k;
                }
                lastKbdMod_ = mod;
                lastKbdKeys_ = keys;
            } else if (len == 72 && (command == cmd_mouse_move || command == cmd_mouse_left ||
                                     command == cmd_mouse_middle || command == cmd_mouse_right ||
                                     command == cmd_mouse_wheel)) {
                lastButtons_ = pkt[16] & 0x1F;
                sumDx_ += readI32(pkt + 20);
                sumDy_ += readI32(pkt + 24);
                moves_++;
            } else {
                // Unsupported commands like cmd_mask_mouse / cmd_unmask_all are silently dropped.
                return false;
            }
        }
        lastIndex_ = number;
        lastCommand_ = command;
        lastNonce_ = nonce;
        lastActivityMs_ = now;
        return true;
    }

    SOCKET sock_ = INVALID_SOCKET;
    unsigned short port_ = 0;
    uint32_t uuid_ = 0;
    std::atomic<bool> stop_{false};
    std::thread worker_;
    std::atomic<int> dropAcks_{0};
    std::atomic<int> delayAckMs_{0};

    mutable std::mutex mtx_;
    bool hasClient_ = false;
    sockaddr_in client_{};
    unsigned short monitorPort_ = 0;
    uint32_t lastIndex_ = 0, lastCommand_ = 0, lastNonce_ = 0;
    long long lastActivityMs_ = 0;
    int moves_ = 0, sumDx_ = 0, sumDy_ = 0, lastButtons_ = 0, connects_ = 0, rejectedKeys_ = 0, restarts_ = 0;
    uint8_t lastKbdMod_ = 0;
    std::array<uint8_t, 6> lastKbdKeys_{};
    uint8_t physMouse_ = 0, physMods_ = 0, physKey0_ = 0;
};

} // namespace

int main() {
    WSADATA wsa{};
    assert(WSAStartup(MAKEWORD(2, 2), &wsa) == 0);

    FiveBoxNetMock mock(0x89A4EDD4u);
    mock.setPhysical(0x01, 0x02, 0x04); // left mouse + LShift + 'A' (HID 0x04)
    const std::string portStr = std::to_string(mock.port());

    // Pre-occupy port 10000 to verify automatic fallback to an ephemeral monitor port.
    SOCKET blocker = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    assert(blocker != INVALID_SOCKET);
    sockaddr_in blkAddr{};
    blkAddr.sin_family = AF_INET;
    blkAddr.sin_addr.s_addr = INADDR_ANY;
    blkAddr.sin_port = htons(10000);
    const bool port10000Blocked = (bind(blocker, reinterpret_cast<sockaddr*>(&blkAddr), sizeof(blkAddr)) == 0);
    if (!port10000Blocked) {
        closesocket(blocker);
        blocker = INVALID_SOCKET;
    }

    // 1. Connect, verify monitor fallback + physical report readback.
    {
        auto conn = std::make_unique<KmboxNetConnection>("127.0.0.1", portStr, "89A4EDD4");
        assert(conn->isOpen());
        assert(conn->linkHealthy());

        bool gotMon = false;
        for (int i = 0; i < 100; ++i) {
            if (conn->monitorMouseLeft() == 1 && conn->monitorKeyboard(4) == 1) {
                gotMon = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        assert(gotMon);
        if (port10000Blocked) {
            assert(conn->monitorPort() != 0 && conn->monitorPort() != 10000);
        }

        // 2. High-frequency moves + dropped ACKs + delayed late ACK (must NOT desync or stall!).
        mock.dropNextNonConnectAcks(2);
        const auto tStart = std::chrono::steady_clock::now();
        for (int i = 0; i < 300; ++i) {
            conn->move(1, -1);
            if (i == 50) mock.delayNextAck(120);
        }
        const auto moveElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - tStart).count();
        assert(moveElapsedMs < 250); // 300 moves must be non-blocking (~a few ms, never 1000ms stalls)
        std::this_thread::sleep_for(std::chrono::milliseconds(160)); // allow delayed ACK to land

        // Wait until all in-flight UDP moves are processed, then verify buttons & keys still stay synced.
        conn->leftDown();
        conn->leftUp();
        assert(conn->keyDown(4));
        assert(conn->keyUp(4));
        assert(conn->linkHealthy());

        // 3. 8 simultaneous keys pressed -> capped to 6 so Five Box accepts every packet!
        for (int k = 4; k < 12; ++k) assert(conn->keyDown(k));
        for (int k = 4; k < 12; ++k) assert(conn->keyUp(k));
        assert(mock.rejectedOversizedKeys() == 0);

        // 4. Unsupported mask/unmask backoff: must trip after 2 timeouts and become instant (<10ms).
        std::bitset<256> keysMask;
        keysMask.set(26);
        std::bitset<6> btnMask;
        btnMask.set(1);
        assert(!conn->setHotkeyMasks(keysMask, btnMask, true, nullptr));
        assert(!conn->maskSupported());
        const auto maskT0 = std::chrono::steady_clock::now();
        assert(!conn->setHotkeyMasks(keysMask, btnMask, true, nullptr));
        assert(!conn->maskPhysicalAxis(0, true));
        const auto maskCachedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - maskT0).count();
        assert(maskCachedMs < 20);
        // Move still works cleanly even after unsupported masks were attempted.
        conn->move(5, 5);
        assert(conn->keyDown(5) && mock.kbdKey0() == 5);
        assert(conn->keyUp(5));

        // 5. Simulated Five Box restart while client keeps sending: watchdog must auto-heal!
        const int prevConnects = mock.connectCount();
        mock.simulateRestart();
        bool reconnected = false;
        for (int iter = 0; iter < 60; ++iter) {
            conn->move(2, -2);
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
            if (mock.connectCount() > prevConnects && conn->linkHealthy() &&
                mock.activeMonitorPort() != 0 && conn->monitorMouseLeft() == 1) {
                reconnected = true;
                break;
            }
        }
        assert(reconnected);
        assert(conn->keyDown(6) && mock.kbdKey0() == 6);
        assert(conn->keyUp(6));
    }

    // 6. Immediate destroy & recreate within Five Box's 3000ms anti-hijack lockout window!
    {
        auto immediateReopen = std::make_unique<KmboxNetConnection>("127.0.0.1", portStr, "89A4EDD4");
        assert(immediateReopen->isOpen());
        assert(immediateReopen->keyDown(7) && mock.kbdKey0() == 7);
        assert(immediateReopen->keyUp(7));
    }

    // 7. NetKeyboardDriver immediate destroy & recreate within 3000ms lockout + ACK drain.
    {
        {
            mouse_driver::NetKeyboardDriver kbd1("127.0.0.1", mock.port(), "89A4EDD4", 0);
            assert(kbd1.isOpen());
            assert(kbd1.keyDown(8) && mock.kbdKey0() == 8);
        }
        mouse_driver::NetKeyboardDriver kbd2("127.0.0.1", mock.port(), "89A4EDD4", 0);
        assert(kbd2.isOpen());
        mock.delayNextAck(100);
        // Force a timeout/late ACK by passing a custom short request? Or just verify normal ops after lockout.
        assert(kbd2.keyDown(9) && mock.kbdKey0() == 9);
        assert(kbd2.keyUp(9));
    }

    if (blocker != INVALID_SOCKET) closesocket(blocker);
    WSACleanup();
    std::cout << "PASS: FiveBox NET non-blocking move, stale-ACK drain, monitor fallback, mask backoff, auto-reconnect, 3s lockout recovery, and 6KRO cap verified.\n";
    return 0;
}
