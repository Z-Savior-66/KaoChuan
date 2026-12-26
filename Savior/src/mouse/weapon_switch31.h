#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace mouse_async {

// 开火后切枪：等待 → 3 → 1 → 1 → 1，每次松键后间隔 20ms。
// 键盘动作由独立线程执行，不占用采集/推理拍；析构时可中断等待并收尾。
class WeaponSwitch31
{
public:
    using TapKey = std::function<bool(int hidKey, int holdMs)>;

    explicit WeaponSwitch31(TapKey tapKey) : tapKey_(std::move(tapKey))
    {
        worker_ = std::thread([this] { run(); });
    }

    ~WeaponSwitch31()
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
        }
        cv_.notify_all();
        if (worker_.joinable()) worker_.join();
    }

    WeaponSwitch31(const WeaponSwitch31&) = delete;
    WeaponSwitch31& operator=(const WeaponSwitch31&) = delete;

    bool request(int afterShotDelayMs)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_ || busy_.load(std::memory_order_acquire) || failed_.load()) return false;
        jobDelayMs_ = std::clamp(afterShotDelayMs, 0, 2000);
        pending_ = true;
        finishedNs_.store(0, std::memory_order_release);
        busy_.store(true, std::memory_order_release);
        cv_.notify_one();
        return true;
    }

    bool busy() const noexcept { return busy_.load(std::memory_order_acquire); }
    bool failed() const noexcept { return failed_.load(std::memory_order_acquire); }
    int64_t finishedNs() const noexcept { return finishedNs_.load(std::memory_order_acquire); }

    void resetFailure()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!busy_.load(std::memory_order_acquire)) failed_.store(false);
    }

private:
    using Clock = std::chrono::steady_clock;

    bool waitUntil(Clock::time_point deadline)
    {
        std::unique_lock<std::mutex> lock(mutex_);
        cv_.wait_until(lock, deadline, [this] { return stopping_; });
        return !stopping_;
    }

    bool send(int hidKey, int holdMs)
    {
        try { return tapKey_ && tapKey_(hidKey, holdMs); }
        catch (...) { return false; }
    }

    void run()
    {
        for (;;)
        {
            int delayMs = 0;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this] { return stopping_ || pending_; });
                if (stopping_) break;
                delayMs = jobDelayMs_;
                pending_ = false;
            }

            bool completed = waitUntil(Clock::now() + std::chrono::milliseconds(delayMs));
            auto previousStart = Clock::time_point{};
            constexpr std::array<int, 4> sequence{0x20, 0x1E, 0x1E, 0x1E};
            for (int key : sequence) {
                if (!completed) break;
                bool sent = false;
                // Never restart at 3 after an incomplete sequence. A failed
                // trailing 1 can retry its own step; an uncertain 3 ends it.
                const int attempts = key == 0x20 ? 1 : 3;
                for (int attempt = 0; attempt < attempts; ++attempt) {
                    if (previousStart != Clock::time_point{}) {
                        // Leave 20 ms hold + 20 ms gap for both firmware-timed
                        // and host-timed taps, including uncertain writes.
                        const auto nextAt = std::max(
                            Clock::now() + std::chrono::milliseconds(20),
                            previousStart + std::chrono::milliseconds(40));
                        if (!waitUntil(nextAt)) break;
                    }
                    previousStart = Clock::now();
                    if (send(key, 20)) { sent = true; break; }
                }
                completed = sent;
            }
            if (previousStart != Clock::time_point{}) {
                constexpr int kEquipSettleMs = 120;
                const int settleMs = completed ? 20 + kEquipSettleMs : 20;
                completed = waitUntil(previousStart + std::chrono::milliseconds(settleMs)) && completed;
            }
            failed_.store(!completed, std::memory_order_release);
            finishedNs_.store(std::chrono::duration_cast<std::chrono::nanoseconds>(
                Clock::now().time_since_epoch()).count(), std::memory_order_release);
            busy_.store(false, std::memory_order_release);
        }
        busy_.store(false, std::memory_order_release);
    }

    TapKey tapKey_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::thread worker_;
    std::atomic<bool> busy_{ false };
    std::atomic<bool> failed_{ false };
    std::atomic<int64_t> finishedNs_{0};
    bool pending_ = false;
    bool stopping_ = false;
    int jobDelayMs_ = 50;
};

}
