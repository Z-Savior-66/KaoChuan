#pragma once
#include "sender.h"
#include <array>
#include <filesystem>
#include <initializer_list>
#include <mutex>
#include <thread>

namespace sender {
// Names must be string literals. Capture workers only append fixed-size records;
// JSON formatting, telemetry and file I/O belong to the writer thread.
class Diagnostics {
public:
    struct Field { const char* name; double value; };
    Diagnostics(const Options& options);
    ~Diagnostics();
    Diagnostics(const Diagnostics&) = delete;
    double ms(Clock::time_point time) const;
    void record(const char* event, uint64_t epoch, uint64_t frame,
                Clock::time_point begin, std::initializer_list<Field> fields = {});
    void message(const std::string& message);
    void complete();
    std::string pathUtf8() const;
    const std::string& sessionId() const { return sessionId_; }
    uint64_t dropped() const { return dropped_.load(); }
    uint64_t fieldOverflow() const { return fieldOverflow_.load(); }
    bool ioFailed() const { return ioFailed_.load(); }
private:
    struct Event {
        const char* name = nullptr;
        double begin = 0, end = 0;
        uint64_t epoch = 0, frame = 0;
        DWORD thread = 0;
        unsigned count = 0;
        std::array<Field, 20> fields{};
    };
    void write();
    static constexpr size_t Capacity = 32768;
    const Clock::time_point start_ = Clock::now();
    std::filesystem::path directory_;
    std::string sessionId_;
    std::mutex mutex_;
    std::vector<Event> events_;
    std::vector<std::string> messages_;
    std::atomic<uint64_t> dropped_{0}, enqueueNs_{0}, enqueueMaxNs_{0}, attempts_{0};
    std::atomic<uint64_t> fieldOverflow_{0};
    std::atomic<bool> ioFailed_{false};
    std::atomic<bool> complete_{false};
    bool normalScheduling_=false;
    HANDLE wake_ = nullptr;
    std::thread writer_;
};
}
