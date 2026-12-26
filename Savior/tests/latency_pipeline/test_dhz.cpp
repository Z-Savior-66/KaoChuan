#include "dhzbox_driver.h"
#include <ws2tcpip.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using mouse_driver::DhzboxMiniDriver;
using namespace std::chrono_literals;
namespace {
int checks = 0;
void require(bool value, const char* message) {
    ++checks;
    if (!value) { std::fprintf(stderr, "FAIL: %s\n", message); std::exit(1); }
}
template<class F> bool eventually(F f, int ms = 1600) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
    do { if (f()) return true; std::this_thread::sleep_for(5ms); } while (std::chrono::steady_clock::now() < end);
    return f();
}
// Only a loopback fixture: models subscription loss, a single firmware monitor
// destination and filtering replies unless registration uses the receiving port.
struct Board {
    SOCKET socket = INVALID_SOCKET;
    unsigned short port = 0;
    int drop = 0;
    bool requireSamePort = false;
    bool replyToControl = false;
    bool respond = true;
    std::atomic<bool> stop{false};
    std::thread thread;
    std::mutex mutex;
    sockaddr_in target{}, control{};
    std::vector<std::string> commands;
    int registrations = 0, disables = 0, samePort = 0;
    explicit Board(int drops = 0, bool strict = false, bool controlReply = false)
        : drop(drops), requireSamePort(strict), replyToControl(controlReply) {
        socket = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        require(socket != INVALID_SOCKET, "fixture socket");
        sockaddr_in addr{}; addr.sin_family = AF_INET; addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        require(bind(socket, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0, "fixture bind");
        int len = sizeof(addr); getsockname(socket, reinterpret_cast<sockaddr*>(&addr), &len); port = ntohs(addr.sin_port);
        thread = std::thread([this] { loop(); });
    }
    ~Board() { stop = true; thread.join(); closesocket(socket); }
    void loop() {
        while (!stop) {
            fd_set read; FD_ZERO(&read); FD_SET(socket, &read); timeval wait{0, 20000};
            if (select(0, &read, nullptr, nullptr, &wait) <= 0) continue;
            char data[512]; sockaddr_in from{}; int len = sizeof(from);
            const int n = recvfrom(socket, data, sizeof(data), 0, reinterpret_cast<sockaddr*>(&from), &len);
            if (n <= 0) continue;
            auto command = DhzboxMiniDriver::encode(std::string(data, n), -88);
            std::lock_guard<std::mutex> lock(mutex);
            commands.push_back(command); control = from;
            unsigned int p = 0;
            if (std::sscanf(command.c_str(), "monitor(%u)", &p) != 1) continue;
            if (!p) { ++disables; target = {}; continue; }
            ++registrations;
            if (p == ntohs(from.sin_port)) ++samePort;
            if (drop > 0) { --drop; continue; }
            if (requireSamePort && p != ntohs(from.sin_port)) continue;
            target = from; if (!replyToControl) target.sin_port = htons(static_cast<unsigned short>(p));
            if (respond) emitLocked("0|0|1|0|0|");
        }
    }
    void emitLocked(const std::string& text) {
        if (target.sin_port) sendto(socket, text.data(), static_cast<int>(text.size()), 0,
                                  reinterpret_cast<const sockaddr*>(&target), sizeof(target));
    }
    void emit(const std::string& text) { std::lock_guard<std::mutex> lock(mutex); emitLocked(text); }
    void resetSubscription() { std::lock_guard<std::mutex> lock(mutex); target = {}; }
    void setRespond(bool enabled) { std::lock_guard<std::mutex> lock(mutex); respond = enabled; }
    int count(int which = 0) { std::lock_guard<std::mutex> lock(mutex); return which == 1 ? disables : which == 2 ? samePort : registrations; }
    bool saw(const std::string& command) {
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& c : commands) if (c == command) return true;
        return false;
    }
    int commandCount(const std::string& command) {
        std::lock_guard<std::mutex> lock(mutex);
        int result = 0; for (const auto& c : commands) if (c == command) ++result;
        return result;
    }
    void emitToControl(const std::string& text) {
        std::lock_guard<std::mutex> lock(mutex);
        sendto(socket, text.data(), static_cast<int>(text.size()), 0,
               reinterpret_cast<const sockaddr*>(&control), sizeof(control));
    }
};
void loss(bool legacy) {
    Board board(1);
    DhzboxMiniDriver driver("127.0.0.1", board.port, 88);
    require(driver.isOpen(), "UDP sender opens");
    require(eventually([&] { return board.count() >= 1; }), "first registration sent");
    const bool confirmed = eventually([&] { return driver.deviceConfirmed(); }, 1800);
    require(legacy ? !confirmed && board.count() == 1 : confirmed && board.count() >= 2,
            "lost first registration recovers without manual reconnect");
    std::puts(legacy ? "REPRODUCED legacy: dropped initial registration leaves hotkeys unavailable" : "PASS dropped initial registration automatically recovers");
}
void sameSocket(bool legacy) {
    Board board(0, true);
    DhzboxMiniDriver driver("127.0.0.1", board.port, 88);
    const bool confirmed = eventually([&] { return driver.deviceConfirmed(); }, 1200);
    require(legacy ? !confirmed && board.count(2) == 0 : confirmed && board.count(2) >= 1,
            "registration source matches report receiving port");
    std::puts(legacy ? "REPRODUCED legacy: subscription source differs from report port" : "PASS registration and report use the same socket");
}
void takeover(bool legacy) {
    Board board;
    auto old = std::make_unique<DhzboxMiniDriver>("127.0.0.1", board.port, 88);
    require(eventually([&] { return old->deviceConfirmed(); }), "old connection confirmed");
    auto current = std::make_unique<DhzboxMiniDriver>("127.0.0.1", board.port, 88);
    require(eventually([&] { return current->deviceConfirmed(); }), "replacement confirmed");
#ifndef DHZ_LEGACY_BASELINE
    require(!old->deviceConfirmed() && old->physicalButtonPressed(2) == -1, "retired driver exposes no stale keys");
    const int oldAttempts = old->monitorRegistrationAttempts();
    std::this_thread::sleep_for(2200ms);
    require(old->monitorRegistrationAttempts() == oldAttempts, "retired listener cannot re-register after takeover");
#endif
    old.reset();
    std::this_thread::sleep_for(150ms);
    board.emit("1|0|0|0|1|");
    const bool updated = eventually([&] { return current->physicalButtonPressed(5) == 1; }, 500);
    require(legacy ? !updated && board.count(1) >= 1 : updated && board.count(1) == 0,
            "old destructor cannot disable replacement listener");
#ifndef DHZ_LEGACY_BASELINE
    current.reset();
    require(eventually([&] { return board.count(1) == 1; }), "only final owner disables monitor");
#endif
    std::puts(legacy ? "REPRODUCED legacy: old destructor disables replacement monitor" : "PASS replacement survives delayed old destructor");
}
#ifndef DHZ_LEGACY_BASELINE
void heldAndRestart() {
    Board board;
    DhzboxMiniDriver driver("127.0.0.1", board.port, 88);
    require(eventually([&] { return driver.physicalButtonPressed(2) == 1; }), "initial held right button");
    board.setRespond(false);
    const int first = board.count();
    require(eventually([&] { return board.count() > first; }, 3000), "quiet subscription renewed");
    require(driver.deviceConfirmed() && driver.physicalButtonPressed(2) == 1, "quiet long hold is not synthesized as released");
    // A restarted box forgets the destination; only a new registration makes
    // subsequent physical button reports arrive again.
    board.resetSubscription(); board.setRespond(true);
    const int before = board.count();
    require(eventually([&] { return board.count() > before; }, 3000), "lost subscription restored after restart");
    board.emit("0|0|0|0|0|");
    require(eventually([&] { return driver.physicalButtonPressed(2) == 0; }), "release arrives after resubscription");
    std::puts("PASS quiet long hold and simulated box restart");
}
void buttonsAndMalformed() {
    Board board;
    DhzboxMiniDriver driver("127.0.0.1", board.port, 88);
    require(eventually([&] { return driver.deviceConfirmed(); }), "button test confirmed");
    for (int bits = 0; bits < 32; ++bits) {
        const int order[] = {0, 2, 1, 3, 4};
        std::string report;
        for (int bit : order) { report += char('0' + ((bits >> bit) & 1)); report += '|'; }
        board.emit(report + "\r\n");
        require(eventually([&] {
            for (int b = 1; b <= 5; ++b) if (driver.physicalButtonPressed(b) != ((bits >> (b - 1)) & 1)) return false;
            return true;
        }), "all physical button combinations and left/middle/right ordering");
    }
    for (const auto& bad : {"0|0|0|0|", "0|0|0|0|0|garbage", "0|0|0|0|2|", "0|0|0|0|0", "0|0|0|0|0|0|"}) {
        board.emit(bad); std::this_thread::sleep_for(30ms);
        require(driver.physicalButtonPressed(5) == 1, "malformed report cannot release physical button");
    }
    board.emit(std::string("0|0|0|0|0|\0", 11));
    require(eventually([&] { return driver.physicalButtonPressed(5) == 0; }), "NUL-terminated report accepted");
    require(driver.physicalButtonPressed(0) == -1 && driver.physicalButtonPressed(6) == -1, "invalid button unknown");
    // Control-source replies are also accepted; outgoing movement is neither
    // mistaken for a button report nor split into blocking 127-count chunks.
    require(driver.move(1500, -900), "one full-range move");
    require(eventually([&] { return board.saw("move(1500,-900)"); }), "movement command preserves full range");
    board.emitToControl("0|1|0|0|0|");
    require(eventually([&] { return driver.physicalButtonPressed(3) == 1; }), "valid report on control source socket accepted");
    for (int i = 0; i < 100; ++i) {
        require(driver.move(1500, -900), "movement send succeeds");
        require(eventually([&] { return board.commandCount("move(1500,-900)") == i + 2; }), "single packet per move");
    }
    require(driver.keyDown(30) && driver.keyUp(30), "keyboard injection retained");
    require(eventually([&] { return board.saw("keydown(KEY_1)") && board.saw("keyup(KEY_1)"); }), "documented keyboard command retained");
    std::puts("PASS 32 button combinations, malformed reports, control-source replies and 101 full-range moves");
}
void keyboardRole() {
    Board board;
    DhzboxMiniDriver primary("127.0.0.1", board.port, 88);
    require(eventually([&] { return primary.deviceConfirmed(); }), "primary confirmed before keyboard role");
    const int before = board.count();
    {
        DhzboxMiniDriver keyboard("127.0.0.1", board.port, 88, false);
        require(keyboard.isOpen() && !keyboard.monitorAvailable() && !keyboard.deviceConfirmed(), "keyboard role has no mouse monitor");
        require(!(keyboard.capabilities() & mouse_driver::kCapPhysicalRead), "keyboard role does not advertise physical mouse input");
        require(keyboard.physicalButtonPressed(2) == -1, "keyboard role cannot expose primary mouse state");
        require(keyboard.keyDown(30) && keyboard.keyUp(30), "keyboard role can inject keys");
        require(eventually([&] { return board.saw("keyup(KEY_1)"); }), "keyboard-only sends arrive");
    }
    require(board.count() == before && board.count(1) == 0, "keyboard connect and destruction never touch monitor");
    board.emit("1|0|0|0|0|");
    require(eventually([&] { return primary.physicalButtonPressed(1) == 1; }), "primary survives keyboard role lifecycle");
    Board second;
    { DhzboxMiniDriver independent("127.0.0.1", second.port, 88);
      require(eventually([&] { return independent.deviceConfirmed(); }), "different endpoint independent listener"); }
    require(primary.deviceConfirmed() && board.count(1) == 0, "closing other endpoint does not affect primary");
    std::puts("PASS keyboard-only lifecycle and independent endpoints");
}
void noResponse(){
    Board board;board.setRespond(false);
    const auto started=std::chrono::steady_clock::now();
    DhzboxMiniDriver driver("127.0.0.1",board.port,88);
    require(std::chrono::steady_clock::now()-started<300ms,"opening sender never waits for a device response");
    require(driver.isOpen()&&!driver.deviceConfirmed(),"UDP readiness is separate from physical input confirmation");
    require(driver.move(17,-9)&&driver.leftDown()&&driver.leftUp(),"movement and buttons send without monitor response");
    require(eventually([&]{return board.saw("move(17,-9)")&&board.saw("left(1)")&&board.saw("left(0)");}),"no-response fixture receives all control commands");
    require(driver.physicalButtonPressed(1)==-1,"missing reports never fabricate physical left button");
    std::puts("PASS DHZ no-response send path and unknown physical input");
}
void invalidConfigAndEncoding() {
    DhzboxMiniDriver invalid("bad-ip", 8888, 88), zero("127.0.0.1", 0, 88);
    require(!invalid.isOpen() && !zero.isOpen(), "invalid endpoints rejected");
    require(!invalid.monitorAvailable() && !invalid.deviceConfirmed(), "invalid connection never reports confirmed");
    require(!invalid.move(1, 2), "invalid connection cannot send");
    require(DhzboxMiniDriver::encode("monitor(12345)", 88) == "wyxsdyb(12345)", "known Rand=88 wire vector");
    for (int key : {-53, -1, 0, 1, 26, 88, 255})
        require(DhzboxMiniDriver::encode(DhzboxMiniDriver::encode("move(-1500,900)KEY1", key), -key) == "move(-1500,900)KEY1", "Rand encode/decode and punctuation preserved");
    std::puts("PASS invalid endpoints and protocol encoding");
}
#endif
}
int main() {
    WSADATA wsa{}; require(WSAStartup(MAKEWORD(2, 2), &wsa) == 0, "fixture WSAStartup");
#ifdef DHZ_LEGACY_BASELINE
    constexpr bool legacy = true;
#else
    constexpr bool legacy = false;
#endif
    loss(legacy); sameSocket(legacy); takeover(legacy);
#ifndef DHZ_LEGACY_BASELINE
    heldAndRestart(); buttonsAndMalformed(); keyboardRole(); noResponse(); invalidConfigAndEncoding();
#endif
    std::printf("PASS DHZ %s: %d checks\n", legacy ? "legacy reproduction" : "recovery", checks);
    WSACleanup();
}
