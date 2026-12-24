#include "mouse/am_trigger.h"
#include "mouse/auto_stop.h"
#include "mouse/trigger_scope.h"
#include "mouse/switch31_shot_gate.h"
#include "mouse/weapon_switch31.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <thread>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr int three = 0x20, one = 0x1E;
int failures = 0;
void check(bool ok, const char* message) {
    if (!ok) { std::cerr << "FAIL: " << message << '\n'; ++failures; }
}
bool waitIdle(mouse_async::WeaponSwitch31& worker) {
    const auto deadline = Clock::now() + 3s;
    while (worker.busy() && Clock::now() < deadline) std::this_thread::sleep_for(1ms);
    check(!worker.busy(), "keyboard sequence finishes within the test deadline");
    return !worker.busy();
}

void exactSequence(bool blockingTap) {
    std::vector<int> keys, holds;
    std::vector<Clock::time_point> starts;
    mouse_async::WeaponSwitch31 worker([&](int key, int hold) {
        keys.push_back(key); holds.push_back(hold); starts.push_back(Clock::now());
        if (blockingTap) std::this_thread::sleep_for(std::chrono::milliseconds(hold));
        return true;
    });
    for (int cycle = 0; cycle < 2; ++cycle) {
        check(worker.request(0), "each accepted shot can submit one keyboard sequence");
        check(!worker.request(0), "an active sequence cannot queue another 3");
        if (!waitIdle(worker)) return;
        check(!worker.failed(), "all four taps complete successfully");
        check(keys.size() == size_t((cycle + 1) * 4), "one shot produces exactly four keyboard taps");
        if (starts.size() >= size_t((cycle + 1) * 4)) {
            for (int step = 1; step < 4; ++step)
                check(starts[cycle * 4 + step] - starts[cycle * 4 + step - 1] >= 35ms,
                      "repeated 1 taps have a complete hold and release gap");
            const auto lastNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
                starts.back().time_since_epoch()).count();
            check(worker.finishedNs() - lastNs >= 135000000,
                  "sequence stays busy through final key-up and equip settling");
        }
    }
    check(keys == std::vector<int>{three, one, one, one, three, one, one, one},
          "two shots produce 3111 then 3111, never 31 repeated within a shot");
    check(std::all_of(holds.begin(), holds.end(), [](int n) { return n == 20; }),
          "every numeric key uses the configured 20 ms tap contract");
}

void retryOnlyFailedOne() {
    std::vector<int> attempts, accepted;
    int ones = 0;
    mouse_async::WeaponSwitch31 worker([&](int key, int) {
        attempts.push_back(key);
        if (key == one && ++ones == 2) return false;
        accepted.push_back(key);
        return true;
    });
    worker.request(0);
    if (!waitIdle(worker)) return;
    check(!worker.failed(), "a transient trailing-key failure recovers in the same sequence");
    check(accepted == std::vector<int>{three, one, one, one},
          "a recovered sequence still accepts one 3 and three 1 taps");
    check(attempts == std::vector<int>{three, one, one, one, one},
          "a retry repeats only the failed 1 and never restarts at 3");
}

void persistentFailure() {
    std::vector<int> attempts;
    bool rejectOne = true;
    mouse_async::WeaponSwitch31 worker([&](int key, int) {
        attempts.push_back(key);
        return key != one || !rejectOne;
    });
    worker.request(0);
    if (!waitIdle(worker)) return;
    check(worker.failed(), "persistent send failure is reported to the shot workflow");
    check(attempts == std::vector<int>{three, one, one, one}, "failed step has bounded retries");
    check(!worker.request(0), "an incomplete sequence cannot automatically start another 3");
    rejectOne = false;
    worker.resetFailure();
    check(worker.request(0), "explicit reactivation can resume after a device failure");
    if (!waitIdle(worker)) return;
    check(!worker.failed() && attempts.size() == 8, "recovered device completes one new 3111 sequence");

    std::vector<int> uncertain;
    mouse_async::WeaponSwitch31 unknownThree([&](int key, int) {
        uncertain.push_back(key); return false;
    });
    unknownThree.request(0);
    if (!waitIdle(unknownThree)) return;
    check(uncertain == std::vector<int>{three} && unknownThree.failed(),
          "an uncertain 3 is not replayed and does not advance into trailing 1 taps");
    check(!unknownThree.request(0), "uncertain first tap cannot form an endless 3 loop");
}

void freshCycleGate() {
    mouse_async::Switch31CycleGate gate;
    gate.onSubmitted();
    check(!gate.acceptsFrame(true, 100), "switching blocks shot acquisition");
    check(!gate.finishIfReady(true, 200), "busy keyboard cannot finish the cycle");
    check(!gate.finishIfReady(false, 0), "missing completion timestamp cannot re-arm the shot");
    check(gate.finishIfReady(false, 200), "actual completion requests one prerequisite reset");
    check(!gate.finishIfReady(false, 200), "completion cannot reset a new preparation twice");
    check(!gate.acceptsFrame(false, 300), "stale detections cannot re-arm after switching");
    check(!gate.acceptsFrame(true, 199) && !gate.acceptsFrame(true, 200),
          "inference captured before completion is rejected even if published later");
    check(gate.acceptsFrame(true, 201), "a post-switch image can start the full next workflow");
    gate.onSubmitted();
    gate.finishIfReady(false, 400);
    check(!gate.acceptsFrame(true, 201) && gate.acceptsFrame(true, 401),
          "each subsequent switch cycle requires its own new image");
}

void repeatFullWorkflow(int scopeMode) {
    boss::ScopeController scope(true);
    boss::AmTriggerFsm fire;
    boss::AutoStopController stop;
    mouse_async::Switch31ShotGate shot;
    mouse_async::Switch31CycleGate cycle;
    std::vector<int> trace;
    mouse_async::WeaponSwitch31 worker([&](int key, int) { trace.push_back(key); return true; });
    fire.configure(boss::AmFireMode::SmartClick, 20);
    int64_t nextCapture = 100;
    for (int round = 0; round < 2; ++round) {
        const int64_t base = 1000 + round * 1000;
        check(cycle.acceptsFrame(true, nextCapture), "next shot starts from a post-switch observation");
        check(!stop.active(), "each switch cycle starts with a new stop preparation");
        check(scope.tick(true, true, scopeMode, 30, base).press_right,
              "each switch cycle opens the scope again");
        trace.push_back(-1); // Scope.
        scope.tick(true, true, scopeMode, 30, base + 50);
        check(scope.ready(true, scopeMode, 30, base + 50, 50), "scope settles before starting fire wait");
        auto action = fire.tick({true, true, 7, base + 50, true, true},
            false, 40, 20, 100, 0, 0, 0, 0, 30);
        check(action.prepare_fire && !action.press_left, "next shot prepares timed stop again");
        stop.markPrepared(); trace.push_back(-2); // Stop.
        action = fire.tick({true, true, 7, base + 90, true, true},
            false, 40, 20, 100, 0, 0, 0, 0, 30);
        check(action.press_left && stop.preparing(), "next shot honors fresh stop and fire waits");
        stop.markFired(base + 90, 60); trace.push_back(-3); // Shot.
        shot.onPress(true, true, 0, 20, base + 90);
        check(fire.releaseIfDue(base + 110), "accepted click releases before switching");
        check(shot.onRelease(base + 110) == 0 && shot.onRelease(base + 111) < 0,
              "one shot releases ownership of exactly one switch sequence");
        check(worker.request(0), "successful shot submits its 3111 sequence");
        cycle.onSubmitted();
        check(!cycle.acceptsFrame(true, nextCapture), "no new preparation starts during switching");
        if (!waitIdle(worker)) return;
        check(cycle.finishIfReady(worker.busy(), worker.finishedNs()), "completed sequence resets the workflow once");
        fire.reset(); scope.forceRelease(); stop.reset();
        check(!cycle.acceptsFrame(true, worker.finishedNs()), "next round cannot use the switching image");
        nextCapture = worker.finishedNs() + 1;
    }
    check(trace == std::vector<int>{-1, -2, -3, three, one, one, one,
                                   -1, -2, -3, three, one, one, one},
          "each 3111 is preceded by a new scope, stop and accepted shot");
}
}

int main() {
    exactSequence(false);
    exactSequence(true);
    retryOnlyFailedOne();
    persistentFailure();
    freshCycleGate();
    repeatFullWorkflow(1);
    repeatFullWorkflow(2);
    if (failures) return 1;
    std::cout << "PASS exact 3111, sync/async timing, bounded step retries, fresh-cycle gate and full shot re-arm\n";
}
