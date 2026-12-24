#define WIN32_LEAN_AND_MEAN
#include "dhzbox_driver.h"
#include "dhz_keys.h"
#include <ws2tcpip.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <thread>
#include <unordered_map>

namespace mouse_driver {
// Firmware has one mouse-report destination per endpoint. A retired instance
// must neither renew its subscription nor turn off a replacement's listener.
// Each lease owns its state, including during global/static driver teardown.
struct DhzboxMiniDriver::MonitorLease {
    struct State {
        std::mutex mutex;
        std::atomic<uint64_t> generation{0};
    };
    std::shared_ptr<State> state;
    uint64_t generation = 0;
    explicit MonitorLease(const sockaddr_in& endpoint) {
        static std::mutex registryMutex;
        static std::unordered_map<uint64_t, std::weak_ptr<State>> registry;
        const uint64_t key = (uint64_t(endpoint.sin_addr.s_addr) << 16) | endpoint.sin_port;
        {
            std::lock_guard<std::mutex> lock(registryMutex);
            state = registry[key].lock();
            if (!state) registry[key] = state = std::make_shared<State>();
        }
        std::lock_guard<std::mutex> lock(state->mutex);
        generation = state->generation.fetch_add(1) + 1;
    }
    bool active() const { return state->generation.load() == generation; }
};

namespace {
int parseButtons(const char* data, int size) {
    // Plain fields are left/middle/right/side1/side2, optionally followed by
    // the keyboard set payload (e.g. "0|0|0|0|0|set()" or "1|0|0|0|0|{'a'}").
    if (size < 10) return -1;
    for (int i = 0; i < 5; ++i)
        if ((data[2*i] != '0' && data[2*i] != '1') || data[2*i+1] != '|') return -1;
    int end = size;
    while (end > 10 && (data[end - 1] == '\r' || data[end - 1] == '\n' ||
                        data[end - 1] == ' '  || data[end - 1] == '\0')) {
        --end;
    }
    if (end > 10) {
        const int rem = end - 10;
        const bool isSetEmpty = (rem == 5 && std::memcmp(data + 10, "set()", 5) == 0);
        const bool isSetNonEmpty = (rem >= 2 && data[10] == '{' && data[end - 1] == '}');
        if (!isSetEmpty && !isSetNonEmpty) return -1;
    }
    return (data[0] - '0') | ((data[4] - '0') << 1) | ((data[2] - '0') << 2) |
           ((data[6] - '0') << 3) | ((data[8] - '0') << 4);
}
}

std::string DhzboxMiniDriver::encode(const std::string& command, int key) {
    std::string out = command;
    const int shift = ((key % 26) + 26) % 26;
    for (char& c : out) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>('a' + (c - 'a' + shift) % 26);
        else if (c >= 'A' && c <= 'Z') c = static_cast<char>('A' + (c - 'A' + shift) % 26);
    }
    return out;
}

DhzboxMiniDriver::DhzboxMiniDriver(const std::string& ip, unsigned short port, int key, bool monitorMouse) : key_(key) {
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { error_ = "WSAStartup failed"; return; }
    wsaStarted_ = true;
    endpoint_.sin_family = AF_INET;
    endpoint_.sin_port = htons(port);
    if (!port || inet_pton(AF_INET, ip.c_str(), &endpoint_.sin_addr) != 1) {
        error_ = "Invalid DHZBox Mini IP/port";
        return;
    }
    socket_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket_ == INVALID_SOCKET) { error_ = "UDP socket failed"; return; }
    // Select the route once. The monitor must bind to that same local address
    // on machines with several adapters (capture/NDI/device network).
    if (connect(socket_, reinterpret_cast<const sockaddr*>(&endpoint_), sizeof(endpoint_)) == SOCKET_ERROR) {
        error_ = "UDP route failed: " + std::to_string(WSAGetLastError());
        closesocket(socket_); socket_ = INVALID_SOCKET;
        return;
    }
    u_long nonblocking = 1;
    if (ioctlsocket(socket_, FIONBIO, &nonblocking) == SOCKET_ERROR) {
        error_ = "UDP nonblocking setup failed";
        closesocket(socket_); socket_ = INVALID_SOCKET;
        return;
    }
    // A keyboard-only secondary must not overwrite mouse reporting or send
    // monitor(0) on disconnect.
    if (!monitorMouse) return;
    sockaddr_in local{};
    int len = sizeof(local);
    if (getsockname(socket_, reinterpret_cast<sockaddr*>(&local), &len) != 0) {
        error_ = "UDP local address unavailable";
        return;
    }
    monitor_ = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (monitor_ == INVALID_SOCKET) { error_ = "Monitor socket failed"; return; }
    local.sin_port = 0;
    if (bind(monitor_, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR) {
        const int error = WSAGetLastError();
        closesocket(monitor_); monitor_ = INVALID_SOCKET;
        error_ = "Monitor bind failed: " + std::to_string(error);
        return;
    }
    len = sizeof(local);
    if (getsockname(monitor_, reinterpret_cast<sockaddr*>(&local), &len) != 0 ||
        ioctlsocket(monitor_, FIONBIO, &nonblocking) == SOCKET_ERROR) {
        setError("Monitor socket setup failed: " + std::to_string(WSAGetLastError()));
        closesocket(monitor_); monitor_ = INVALID_SOCKET;
        return;
    }
    monitorPort_ = ntohs(local.sin_port);
    monitorLease_ = std::make_unique<MonitorLease>(endpoint_);
    monitorAvailable_ = true;
    // Keep the listener even if the initial UDP write fails, so the background
    // retry can recover without requiring the user to reconnect.
    registerMonitor(true);
    monitorThread_ = std::thread(&DhzboxMiniDriver::monitorLoop, this);
}

DhzboxMiniDriver::~DhzboxMiniDriver() {
    for(int hid=1;hid<256;++hid)if(heldKeys_.test(hid))keyUp(hid);
    for(int b=1;b<=5;++b) if(ownedMasks_[b]) maskPhysicalButton(b,false);
    for(int a=0;a<2;++a) if(ownedAxisMasks_[a]) maskPhysicalAxis(a,false);
    stop_ = true;
    if (monitorThread_.joinable()) monitorThread_.join();
    registerMonitor(false);
    if (monitor_ != INVALID_SOCKET) { closesocket(monitor_); monitor_ = INVALID_SOCKET; }
    if (socket_ != INVALID_SOCKET) closesocket(socket_);
    if (wsaStarted_) WSACleanup();
}

uint32_t DhzboxMiniDriver::capabilities() const {
    uint32_t c = kCapMove | kCapButtonLeft | kCapButtonRight | kCapButtonMiddle | kCapButtonSide | kCapWheel | kCapKeyboard;
    if (monitorAvailable()) c |= kCapPhysicalRead;
    return c;
}

bool DhzboxMiniDriver::send(const std::string& command) {
    if (!isOpen()) return false;
    const std::string wire = encode(command, key_);
    std::lock_guard<std::mutex> lock(sendMutex_);
    const int n = ::send(socket_, wire.data(), static_cast<int>(wire.size()), 0);
    if (n == static_cast<int>(wire.size())) { setError({}); return true; }
    setError("UDP send failed: " + std::to_string(WSAGetLastError()));
    return false;
}

bool DhzboxMiniDriver::monitorAvailable() const {
    return monitorAvailable_ && monitorLease_ && monitorLease_->active();
}

bool DhzboxMiniDriver::deviceConfirmed() const {
    return monitorAvailable() && buttons_.load(std::memory_order_acquire) >= 0;
}

bool DhzboxMiniDriver::registerMonitor(bool enabled) {
    if (!monitorLease_ || monitor_ == INVALID_SOCKET) return false;
    std::lock_guard<std::mutex> lock(monitorLease_->state->mutex);
    if (!monitorLease_->active()) return false;
    if (enabled) {
        ++monitorAttempts_;
        // 先发送 monitor(0)（默认 key=88 编码即为 wyxsdyb(0)）探测并激活盒子的状态回包，
        // 再发送 monitor(monitorPort_) 绑定本地监听端口。
        const auto probeWire = encode("monitor(0)", key_);
        sendto(monitor_, probeWire.data(), static_cast<int>(probeWire.size()), 0,
            reinterpret_cast<const sockaddr*>(&endpoint_), sizeof(endpoint_));
    }
    const auto wire = encode("monitor(" + std::to_string(enabled ? monitorPort_ : 0) + ")", key_);
    // Register on the receiving socket: reply packets use the same local UDP
    // flow instead of an otherwise unsolicited ephemeral destination.
    const int n = sendto(monitor_, wire.data(), static_cast<int>(wire.size()), 0,
        reinterpret_cast<const sockaddr*>(&endpoint_), sizeof(endpoint_));
    const int error = n == SOCKET_ERROR ? WSAGetLastError() : 0;
    if (!enabled) monitorLease_->state->generation.fetch_add(1);
    if (n == static_cast<int>(wire.size())) return true;
    setMonitorError("Monitor registration failed: " + std::to_string(error));
    return false;
}

bool DhzboxMiniDriver::move(int dx, int dy) {
    if (!dx && !dy) return true;
    // DHZ firmware splits moves above 127 itself. Host-side splitting and
    // Sleep(1) added a blocking wait and many UDP packets to each control frame.
    char command[64];
    std::snprintf(command, sizeof(command), "move(%d,%d)", dx, dy);
    return send(command);
}

std::string DhzboxMiniDriver::lastError() const {
    std::lock_guard<std::mutex> lock(errorMutex_);
    return error_.empty() ? monitorError_ : error_ + (monitorError_.empty() ? "" : "; " + monitorError_);
}

void DhzboxMiniDriver::setError(std::string error) {
    std::lock_guard<std::mutex> lock(errorMutex_);
    error_ = std::move(error);
}

void DhzboxMiniDriver::setMonitorError(std::string error) {
    std::lock_guard<std::mutex> lock(errorMutex_);
    monitorError_ = std::move(error);
}

bool DhzboxMiniDriver::button(int b,bool down) {
    static const char* names[]={"","left","right","middle","side1","side2"};
    return b>=1 && b<=5 && send(std::string(names[b])+(down ? "(1)" : "(0)"));
}

bool DhzboxMiniDriver::wheel(int delta) { return send("wheel(" + std::to_string(delta) + ")"); }
bool DhzboxMiniDriver::keyDown(int hid){
    const auto name=dhzKeyName(hid);if(name.empty())return false;
    std::lock_guard<std::mutex> lock(keyMutex_);heldKeys_.set(hid);
    return send("keydown("+name+")");
}
bool DhzboxMiniDriver::keyUp(int hid){
    const auto name=dhzKeyName(hid);if(name.empty())return false;
    std::lock_guard<std::mutex> lock(keyMutex_);const bool ok=send("keyup("+name+")");
    if(ok)heldKeys_.reset(hid);return ok;
}
bool DhzboxMiniDriver::tapKey(int hid,int holdMs,int modifiers){
    if(dhzKeyName(hid).empty())return false;
    bool ok=true;for(int i=0;i<8;++i)if(modifiers&(1<<i))ok=keyDown(224+i)&&ok;
    ok=keyDown(hid)&&ok;
    if(ok)std::this_thread::sleep_for(std::chrono::milliseconds(std::clamp(holdMs,1,500)));
    ok=keyUp(hid)&&ok;
    for(int i=0;i<8;++i)if(modifiers&(1<<i))ok=keyUp(224+i)&&ok;
    return ok;
}

bool DhzboxMiniDriver::maskPhysicalAxis(int axis, bool enabled) {
    if(axis<0 || axis>1) return false;
    if(!enabled && !ownedAxisMasks_[axis]) return true;
    if(enabled) ownedAxisMasks_[axis]=true;
    const bool ok=send(std::string("mask_")+(axis==0 ? "x" : "y")+(enabled ? "(1)" : "(0)"));
    if(ok && !enabled) ownedAxisMasks_[axis]=false;
    return ok;
}

bool DhzboxMiniDriver::maskPhysicalButton(int button, bool enabled) {
    static const char* names[]={"","left","right","middle","side1","side2"};
    if(button<1 || button>5) return false;
    if(enabled) ownedMasks_[button]=true; // Retain uncertain writes for cleanup.
    const bool ok=send(std::string("mask_")+names[button]+(enabled ? "(1)" : "(0)"));
    if(ok && !enabled) ownedMasks_[button]=false;
    return ok;
}

void DhzboxMiniDriver::monitorLoop() {
    using Clock = std::chrono::steady_clock;
    auto lastRegistration = Clock::now();
    auto lastReport = Clock::time_point{};
    char data[256];
    while (!stop_ && monitorLease_->active()) {
        const auto now = Clock::now();
        const auto retry = lastReport == Clock::time_point{} ? std::chrono::milliseconds(500) : std::chrono::milliseconds(2000);
        if (now - lastRegistration >= retry &&
            (lastReport == Clock::time_point{} || now - lastReport >= retry)) {
            registerMonitor(true);
            lastRegistration = now;
        }
        fd_set read; FD_ZERO(&read); FD_SET(monitor_, &read); FD_SET(socket_, &read);
        timeval timeout{0, 100000};
        const int ready = select(0, &read, nullptr, nullptr, &timeout);
        if (ready == SOCKET_ERROR) {
            buttons_ = -1; lastReport = {};
            setMonitorError("Monitor receive failed: " + std::to_string(WSAGetLastError()));
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        for (SOCKET receiver : {monitor_, socket_}) {
            if (!FD_ISSET(receiver, &read)) continue;
            sockaddr_in sender{}; int senderLength = sizeof(sender);
            const int n = recvfrom(receiver, data, sizeof(data), 0,
                reinterpret_cast<sockaddr*>(&sender), &senderLength);
            if (n == SOCKET_ERROR) {
                const int error = WSAGetLastError();
                if (error != WSAEWOULDBLOCK) {
                    buttons_ = -1; lastReport = {};
                    setMonitorError("Monitor receive failed: " + std::to_string(error));
                }
                continue;
            }
            if (sender.sin_addr.s_addr != endpoint_.sin_addr.s_addr) continue;
            const int bits = parseButtons(data, n);
            if (bits < 0 || !monitorLease_->active()) continue;
            buttons_.store(bits, std::memory_order_release);
            lastReport = Clock::now();
            setMonitorError({});
        }
    }
}

int DhzboxMiniDriver::physicalButtonPressed(int button) const {
    const int bits = buttons_.load();
    return (!monitorAvailable() || bits < 0 || button < 1 || button > 5) ? -1 : (bits >> (button - 1)) & 1;
}
}
