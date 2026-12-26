#include "license/heartbeat_policy.h"
#include "license/heartbeat_worker.h"

#include <cstdlib>
#include <iostream>
#include <stdexcept>

using license::HeartbeatPolicy;

constexpr bool disconnects_on_third_failure() {
    HeartbeatPolicy policy;
    if (policy.recordResult(true) || policy.consecutiveFailures() != 0) return false;
    if (policy.recordResult(false) || policy.consecutiveFailures() != 1) return false;
    if (policy.recordResult(false) || policy.consecutiveFailures() != 2) return false;
    if (!policy.recordResult(false) || policy.consecutiveFailures() != 3) return false;
    // Repeated delivery of a failed result must never overflow the counter.
    for (int i = 0; i < 1000; ++i)
        if (!policy.recordResult(false) || policy.consecutiveFailures() != 3) return false;
    return true;
}

constexpr bool successful_check_resets_the_entire_streak() {
    HeartbeatPolicy policy;
    if (policy.recordResult(false) || policy.recordResult(false)) return false;
    if (policy.recordResult(true) || policy.consecutiveFailures() != 0) return false;
    if (policy.recordResult(false) || policy.recordResult(false)) return false;
    return policy.recordResult(false);
}

constexpr bool intermittent_failures_keep_the_session_running() {
    HeartbeatPolicy policy;
    for (int i = 0; i < 100; ++i) {
        if (policy.recordResult(false) || policy.recordResult(false)) return false;
        if (policy.recordResult(true) || policy.consecutiveFailures() != 0) return false;
    }
    return true;
}

static_assert(HeartbeatPolicy::intervalMs == 10800000, "Heartbeat interval must stay three hours");
static_assert(HeartbeatPolicy::failureLimit == 3);
static_assert(HeartbeatPolicy::recommendedSessionTtlSeconds == 43200);
static_assert(disconnects_on_third_failure());
static_assert(successful_check_resets_the_entire_streak());
static_assert(intermittent_failures_keep_the_session_running());
static_assert(HeartbeatPolicy::firstDelayMs(0) == 10800000);
static_assert(HeartbeatPolicy::firstDelayMs(30000) == 10770000);
static_assert(HeartbeatPolicy::startupRetryDelayMs(0) == 1500);
static_assert(HeartbeatPolicy::startupRetryDelayMs(3000) == 4500);

void require(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

void test_startup_retries() {
    for (const std::string error : {"connect_failed", "http_429", "http_503", "bad_http_response"}) {
        int checks = 0, waits = 0;
        std::string lastError;
        const bool authorized = license::CheckStartupAuthorization([&](std::string* out) {
            ++checks;
            *out = checks == 1 ? error : "";
            return checks == 2;
        }, [&](int delay) { ++waits; require(delay >= 1500 && delay <= 4500, "bounded retry delay"); },
            123, &lastError);
        require(authorized && checks == 2 && waits == 1 && lastError.empty(), "transient startup failure recovers");
    }
    for (const std::string error : {"http_401", "http_403", "cert_pin_mismatch", "response_signature_invalid",
                                   "response_clock_skew", "response_nonce_mismatch", "response_envelope_invalid", "session_rejected"}) {
        int checks = 0;
        std::string lastError;
        require(!license::CheckStartupAuthorization([&](std::string* out) {
            ++checks; *out = error; return false;
        }, [](int) { require(false, "security rejection must not retry"); }, 0, &lastError), "startup remains mandatory");
        require(checks == 1 && lastError == error, "preserve rejection reason");
    }
    int checks = 0, waits = 0;
    std::string error;
    require(!license::CheckStartupAuthorization([&](std::string* out) {
        ++checks; *out = "http_503"; return false;
    }, [&](int) { ++waits; }, 0, &error), "unavailable server still denies startup");
    require(checks == 2 && waits == 1, "never amplify startup into unlimited retries");
}

void test_twenty_client_schedule() {
    int delays[20]{};
    for (unsigned i = 0; i < 20; ++i) {
        delays[i] = HeartbeatPolicy::firstDelayMs(i * 15485863u);
        require(delays[i] >= 10770000 && delays[i] <= 10800000, "first check never later than three hours");
        for (unsigned j = 0; j < i; ++j)
            require(delays[i] != delays[j], "simultaneous client launches get different phases");
    }
}

void test_slow_check_is_nonblocking_and_never_overlaps() {
    license::HeartbeatWorker worker;
    std::promise<void> entered, release;
    auto released = release.get_future().share();
    auto enteredFuture = entered.get_future();
    require(worker.start([&] {
        entered.set_value();
        released.wait();
        license::HeartbeatResult result;
        result.authorized = true;
        return result;
    }), "start background check");
    require(enteredFuture.wait_for(std::chrono::seconds(3)) == std::future_status::ready, "worker really runs in background");
    auto poll = std::async(std::launch::async, [&] {
        license::HeartbeatResult result;
        return worker.poll(&result);
    });
    const bool responsive = poll.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
    if (!responsive) release.set_value();
    require(responsive && !poll.get(), "GUI polling returns while network check is blocked");
    require(!worker.start([] { return license::HeartbeatResult{}; }), "overlapping timer tick cannot send another request");
    release.set_value();
    worker.wait();
    require(!worker.start([] { return license::HeartbeatResult{}; }), "completed but unread round must not be discarded");
    license::HeartbeatResult result;
    require(worker.poll(&result) && result.authorized, "complete background result is delivered");
    require(!worker.poll(&result), "each round counted exactly once");
    require(worker.start([]() -> license::HeartbeatResult { throw std::runtime_error("test"); }), "next round starts after consumption");
    worker.wait();
    require(worker.poll(&result) && !result.authorized && result.error == "check_exception", "worker exception is a failed round");
}

int main() {
    test_startup_retries();
    test_twenty_client_schedule();
    test_slow_check_is_nonblocking_and_never_overlaps();
    std::cout << "PASS: heartbeat policy, startup retry, 20-client phases and slow background checks\n";
}
