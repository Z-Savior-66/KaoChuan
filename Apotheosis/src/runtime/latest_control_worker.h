#pragma once
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace runtime {
// One pending update, not a queue of outdated aiming commands. The callback
// reads a complete detection batch under DetectionBuffer::mutex.
class LatestControlWorker {
public:
    explicit LatestControlWorker(std::function<void()> update,
                                 std::function<void()> maintenance = {})
        : update_(std::move(update)), maintenance_(std::move(maintenance)),
          thread_([this] { run(); }) {}
    LatestControlWorker(const LatestControlWorker&) = delete;
    LatestControlWorker& operator=(const LatestControlWorker&) = delete;
    ~LatestControlWorker() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        cv_.notify_one();
        thread_.join();
    }
    void notify() {
        {
            std::lock_guard lock(mutex_);
            pending_ = true;
        }
        cv_.notify_one();
    }
private:
    void run() {
        for (;;) {
            std::unique_lock lock(mutex_);
            const auto ready = [this] { return stopping_ || pending_; };
            if (maintenance_) {
                if (!cv_.wait_for(lock, std::chrono::milliseconds(5), ready)) {
                    lock.unlock();
                    maintenance_();
                    continue;
                }
            } else {
                cv_.wait(lock, ready);
            }
            if (stopping_) return;
            pending_ = false;
            lock.unlock();
            update_();
        }
    }
    std::function<void()> update_;
    std::function<void()> maintenance_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool pending_ = false, stopping_ = false;
    std::thread thread_;
};
}
