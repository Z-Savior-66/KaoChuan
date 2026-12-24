#pragma once

#include <chrono>
#include <future>
#include <string>
#include <utility>

namespace license {

struct HeartbeatResult {
    bool authorized = false;
    std::string stage;
    std::string error;
    int sessionTtlSeconds = 0;
    long long elapsedMs = 0;
};

// Own exactly one check. The GUI polls readiness without waiting on the network;
// destruction joins any outstanding check before its dependencies go away.
class HeartbeatWorker {
public:
    template<class Check>
    bool start(Check check) {
        if (pending_.valid()) return false;
        pending_ = std::async(std::launch::async, [check = std::move(check)]() mutable {
            const auto started = std::chrono::steady_clock::now();
            HeartbeatResult result;
            try {
                result = check();
            } catch (...) {
                result.stage = "worker";
                result.error = "check_exception";
            }
            result.elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started).count();
            return result;
        });
        return true;
    }

    bool poll(HeartbeatResult* result) {
        if (!pending_.valid() || pending_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
            return false;
        *result = pending_.get();
        return true;
    }

    void wait() {
        if (pending_.valid()) pending_.wait();
    }

private:
    std::future<HeartbeatResult> pending_;
};

} // namespace license
