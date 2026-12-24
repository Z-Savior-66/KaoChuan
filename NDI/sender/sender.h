#pragma once
#include "ndi/ndi_runtime.h"
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace sender {
using Clock = std::chrono::steady_clock;
inline constexpr char BuildVersion[] = "NDI-MODE-20261014-8";
struct Options {
    std::string name = "Apotheosis";
    int monitor = 0, side = 416, fps = 240, seconds = 0;
    // Synthetic input-rate control; zero follows the output target.
    int patternFps = 0;
    // Quantize synthetic arrivals to a display refresh for cadence regression.
    int patternRefresh = 0;
    bool list = false, pattern = false, staticPattern = false, jitter = false;
    bool uyvy = true, captureOnly = false, plaintext = false, serialCapture = false;
    bool gpuUyvy = false;
    // Diagnostic control for comparing the original Map/timer retry path.
    bool pollingReadback = false;
    // Retain the previous single-device polling path for a direct comparison.
    bool legacyCapture = false;
    // Retain the two-device shared ROI path as an explicit diagnostic control.
    bool splitCapture = false;
    bool normalScheduling = false;
    bool traceStages = true, traceGpuAll = false;
    // Diagnostic surface acquisition only: no ROI copy, readback or video send.
    bool acquireOnly = false;
    // Event-driven submission, one latest pending image, no scheduled repeats.
    // fps is NDI's nominal frame rate in this mode, not a sampling clock.
    bool latestFrame = false;
};
struct Pixels {
    std::vector<unsigned char> bytes;
    int width = 0, height = 0, stride = 0;
    NDIlib_FourCC_video_type_e format = NDIlib_FourCC_video_type_BGRX;
    std::string metadata;
    uint64_t sequence = 0, epoch = 0;
    Clock::time_point captured, ready;
};
using Buffer = std::shared_ptr<Pixels>;
using Report = std::function<void(const std::string&)>;
void run(const Options& options, HANDLE stop, const Report& report);
int ui(HINSTANCE instance, bool selfTest = false);
inline void check(HRESULT hr, const char* action) {
    if (FAILED(hr)) throw std::runtime_error(std::string(action) + " failed, HRESULT=" + std::to_string(static_cast<unsigned long>(hr)));
}
inline bool stopped(HANDLE event) { return WaitForSingleObject(event, 0) == WAIT_OBJECT_0; }
inline int64_t qpcNow() { LARGE_INTEGER value{}; QueryPerformanceCounter(&value); return value.QuadPart; }
inline uint64_t threadCycles() { ULONG64 value=0; return QueryThreadCycleTime(GetCurrentThread(),&value)?value:0; }
class Timer {
public:
    Timer() {
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer_) timer_ = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        if (!timer_) throw std::runtime_error("Cannot create high resolution timer");
    }
    ~Timer() { CloseHandle(timer_); }
    DWORD wait(Clock::time_point deadline, HANDLE stop, HANDLE wake = nullptr) {
        const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline - Clock::now()).count();
        if (stopped(stop)) return WAIT_OBJECT_0;
        if (ns <= 0) return WAIT_OBJECT_0+1;
        LARGE_INTEGER due; due.QuadPart = -(ns + 99) / 100;
        if (!SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) throw std::runtime_error("Cannot set frame timer");
        HANDLE events[]{stop, timer_, wake};
        const auto result = WaitForMultipleObjects(wake ? 3 : 2, events, FALSE, INFINITE);
        if (result == WAIT_FAILED) throw std::runtime_error("Cannot wait for frame timer");
        return result;
    }
private:
    HANDLE timer_ = nullptr;
};
}
