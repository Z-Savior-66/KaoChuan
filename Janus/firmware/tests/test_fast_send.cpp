// Real encoder/connection against a fixed-storage transport; never opens I/O.
#include "janus_connection.h"
#include "recent_events.h"
extern "C" {
#include "proto.h"
}
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <thread>

static thread_local bool trackAllocations;
static thread_local size_t allocations;
void* operator new(size_t n) {
    if (trackAllocations) ++allocations;
    if (void* p = std::malloc(n ? n : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }
#define CHECK(x) do { if (!(x)) { std::printf("FAIL line %d: %s\n", __LINE__, #x); return 1; } } while (0)
class MemoryTransport final : public janus::ITransport {
    std::string error_;
public:
    std::array<uint8_t, janus::kMaxFrame> bytes{};
    size_t length = 0;
    int send(const uint8_t* data, size_t n) override {
        if (n > bytes.size()) return -1;
        std::memcpy(bytes.data(), data, n); length = n; return static_cast<int>(n);
    }
    int recv(uint8_t*, size_t) override { std::this_thread::sleep_for(std::chrono::milliseconds(1)); return 0; }
    bool ok() const override { return true; }
    const char* name() const override { return "memory"; }
    const std::string& lastError() const override { return error_; }
    void setRecvTimeout(int) override {}
};
int main() {
    std::array<uint8_t, 65> payload;
    for (size_t i = 0; i < payload.size(); ++i) payload[i] = static_cast<uint8_t>(i * 41);
    for(size_t n=0;n<payload.size();n++){
        uint16_t reference=0xffff;
        for(size_t i=0;i<n;i++){
            reference^=payload[i];
            for(unsigned bit=0;bit<8;bit++)reference=static_cast<uint16_t>((reference>>1)^((reference&1)?0xA001:0));
        }
        CHECK(janus::crc16(payload.data(),n)==reference && proto_crc16(payload.data(),static_cast<uint32_t>(n))==reference);
    }
    for (size_t n = 0; n <= 64; ++n) for (unsigned seq : {0u, 127u, 255u}) {
        std::array<uint8_t, 71> out{}, expected{};
        const auto length = janus::buildFrameTo(out, 0x02, static_cast<uint8_t>(seq), true, std::span(payload.data(), n));
        const auto reference = proto_build(expected.data(), 0x02, static_cast<uint8_t>(seq), 1, payload.data(), static_cast<uint8_t>(n));
        CHECK(length == reference && !std::memcmp(out.data(), expected.data(), length));
        out.fill(0xCC);
        CHECK(!janus::buildFrameTo(std::span(out.data(), length - 1), 2, 0, false, std::span(payload.data(), n)));
        for (auto byte : out) CHECK(byte == 0xCC);
    }
    std::array<uint8_t, 71> out;
    out.fill(0xAA); CHECK(!janus::buildFrameTo(out, 2, 0, false, payload));
    for (auto byte : out) CHECK(byte == 0xAA);
    std::memcpy(out.data(), payload.data(), 12);
    CHECK(janus::buildFrameTo(out, 4, 0, false, std::span<const uint8_t>(out.data(), 12)) == 19);
    CHECK(!std::memcmp(out.data() + 5, payload.data(), 12));
    auto transport = std::make_unique<MemoryTransport>(); auto* memory = transport.get();
    janus::JanusConnection connection(std::move(transport));
    const std::array<uint8_t, 4> move{1, 0, 2, 0};
    const auto measure = [&](bool fast) {
        allocations = 0; trackAllocations = true;
        const auto start = std::chrono::steady_clock::now();
        for (unsigned i = 0; i < 10000; ++i) {
            if (fast) connection.sendCommand(janus::kCmdMove, move);
            else connection.sendFrame(janus::cmd::move(1, 2));
        }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        trackAllocations = false;
        std::printf("%s: %zu allocations, %.1f ns/frame\n", fast ? "stack send" : "vector send", allocations,
                    std::chrono::duration<double, std::nano>(elapsed).count() / 10000);
        return allocations;
    };
    measure(false); CHECK(measure(true) == 0);
    CHECK(memory->length == 11 && memory->bytes[4] == janus::kCmdMove);
    CHECK(!std::memcmp(memory->bytes.data() + 5, move.data(), move.size()));
    CHECK(!connection.sendCommand(1, payload));
    mouse_async::RecentEvents<unsigned, 3> events;
    for (unsigned i = 0; i < 10000; ++i) events.push(i);
    std::array<unsigned, 3> recent{};
    CHECK(events.drain(std::span(recent.data(), 1)) == 1 && recent[0] == 9997);
    CHECK(events.drain(recent) == 2 && recent[0] == 9998 && recent[1] == 9999);
    CHECK(events.drain(recent) == 0);
    std::puts("PASS: wire compatibility, capacity checks, overlapping payload, zero-allocation send and recent-event order");
}
