#include "mouse/am_trigger.h"
#include "mouse/auto_stop.h"
#include "mouse/post_shot_target.h"
#include "mouse/trigger_release.h"
#include "mouse/trigger_output.h"
#include "runtime/latest_control_worker.h"

#include <atomic>
#include <chrono>
#include <future>
#include <iostream>

namespace {
int failures = 0;
void check(bool ok, const char* message) {
    if (!ok) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void repeatedStopPreparation(boss::AmFireMode mode) {
    boss::AmTriggerFsm fire;
    boss::AutoStopController stop;
    fire.configure(mode, 60);
    int preparedAt = -1;
    int lastReleasedAt = -1;
    int shots = 0;
    int preparations = 0;
    // Exercise the caller's acceptance gate, including post-shot mask expiry.
    for (int now = 100; now <= 900; now += 10) {
        if (stop.shouldCancel(now)) stop.reset();
        const auto action = fire.tick({true, true, 7, now, true},
            false, 50, 20, 100, 0, 0, 0, 0, 30);
        if (action.prepare_fire) {
            check(!action.press_left, "preparation never presses left in the same observation");
            stop.markPrepared();
            preparedAt = now;
            ++preparations;
        }
        if (action.release_left) lastReleasedAt = now;
        if (action.press_left) {
            check(stop.preparing(), "every click has a fresh keyboard-stop preparation");
            check(now - preparedAt >= 30, "every click receives the full stop lead time");
            check(lastReleasedAt < 0 || now - lastReleasedAt >= 100,
                  "stop preparation never bypasses release-to-press cooldown");
            const int firstShotAt = mode == boss::AmFireMode::Burst ? 150 : 130;
            check(now == firstShotAt + shots * 150,
                  "subsequent clicks repeat stop lead time without repeating initial wait");
            if (!stop.preparing()) {
                fire.reset();
                continue;
            }
            ++shots;
            stop.markFired(now, 40);
        }
    }
    check(shots >= 4 && preparations >= shots, "timed stop supports uninterrupted repeated clicks");
    const bool wasPressed = fire.pressed();
    check(fire.reset() == wasPressed && !fire.pressed(), "reset leaves no pressed state");
}

void targetLossCooldown(boss::AmFireMode mode) {
    boss::AmTriggerFsm fire;
    boss::ScopeController scope(true);
    fire.configure(mode, 60);
    auto tick = [&](bool hit, int now) {
        return fire.tick({hit, true, hit ? 7 : -1, now, hit},
            false, 0, 20, 120, 0, 0, 0, 0);
    };
    check(tick(true, 100).press_left, "target-loss scenario starts with an accepted press");
    // The production loss helper must retain the interval from the last tick.
    const auto lost = boss::releaseOnTargetLoss(fire, scope, 0, 110, 60);
    check(lost.left && !fire.pressed() && fire.started(),
          "brief target loss releases left but preserves the click cycle");
    check(!boss::releaseOnTargetLoss(fire, scope, 0, 115, 60).left,
          "repeated loss observations do not release twice or restart cooldown");
    check(!tick(true, 120).press_left, "reacquisition cannot immediately fire");
    check(!tick(true, 130).press_left, "reacquisition keeps the configured cooldown");
    check(!tick(true, 229).press_left, "cooldown lasts until release plus configured interval");
    check(tick(true, 230).press_left, "reacquired target resumes at the original deadline");

    fire.reset();
    tick(true, 300);
    check(!tick(false, 310).release_left, "zone miss does not truncate a configured press");
    check(tick(false, 320).release_left, "off-zone click releases at its normal deadline");
    check(!tick(true, 321).press_left, "zone miss also preserves configured cooldown");
}

void unchangedModeRules() {
    {
        boss::AmTriggerFsm fire;
        fire.configure(boss::AmFireMode::SmartContinuous, 20);
        check(!fire.tick({false, true, 1, 100, true}, true, 0, 20, 120, 0, 0, 0, 0).press_left,
              "target presence cannot start a sustained press outside the zone");
        check(fire.tick({true, true, 1, 110, true}, true, 0, 20, 120, 0, 0, 0, 0).press_left,
              "sustained mode begins on a zone hit");
        fire.confirmPress(110);
        check(!fire.tick({false, true, 1, 200, true}, true, 0, 20, 120, 0, 0, 0, 0).release_left,
              "active sustained mode retains its target-presence rule");
        check(!fire.tick({false, false, 1, 210, true}, true, 0, 20, 120, 0, 0, 0, 0).release_left &&
              fire.pressed(), "a transient scope prerequisite cannot release an accepted sustained press");
        check(fire.reset(), "explicit deactivation releases the sustained press");
    }
    boss::AmTriggerFsm fire;
    fire.configure(boss::AmFireMode::SmartClick, 20);
    check(fire.tick({true, true, 1, 100, true}, false, 100, 20, 120, 0, 0, 0, 0).press_left,
          "unscoped smart click still skips its initial delay");
    fire.reset();
    check(!fire.tick({true, true, 1, 200, true, true}, false, 100, 20, 120, 0, 0, 0, 0).press_left,
          "scoped smart click still honors its initial delay");
    check(!fire.tick({true, true, 1, 299, true, true}, false, 100, 20, 120, 0, 0, 0, 0).press_left,
          "scoped click cannot fire before its initial deadline");
    check(fire.tick({true, true, 1, 300, true, true}, false, 100, 20, 120, 0, 0, 0, 0).press_left,
          "scoped click fires at its initial deadline");
}

void smartTriggerTransitions() {
    using Guard = boss::PostShotTargetGuard;
    boss::ScopeController scope(true);
    check(scope.tick(true,true,1,20,100).press_right, "automatic scope opens with a tap");
    check(!scope.takeTapReleaseIfDue(129) && scope.takeTapReleaseIfDue(130),
          "right click closes on schedule without another detection frame");
    scope.retryTapRelease(135);
    check(scope.takeTapReleaseIfDue(136) && !scope.takeTapReleaseIfDue(137),
          "an unconfirmed tap release remains eligible for retry");

    boss::AmTriggerFsm fire;
    fire.configure(boss::AmFireMode::SmartClick,0);
    check(fire.tick({true,true,7,150,true},false,0,25,30,0,0,0,0).press_left,
          "smart click starts when ready");
    fire.confirmPress(152);
    check(!fire.tick({false,false,-1,160,false},false,0,25,30,0,0,0,0).release_left,
          "a transient prerequisite cannot truncate an accepted click");
    check(fire.tick({false,false,-1,177,false},false,0,25,30,0,0,0,0).release_left,
          "smart click still releases at its acknowledged deadline");
    check(!fire.tick({true,true,7,206,true},false,0,25,30,0,0,0,0).press_left,
          "smart click retains its cooldown");

    fire.configure(boss::AmFireMode::SmartContinuous,0);
    check(fire.tick({true,true,7,300,true},true,0,25,0,0,0,0,0).press_left,
          "smart sustained starts a single press");
    fire.confirmPress(300);
    Guard target;
    const std::vector<control::Candidate> present{{{100,100,20,40},1,.9}};
    const std::vector<control::Candidate> elsewhere{{{300,100,20,40},1,.9}};
    target.arm(1,present.front().box,300000000);
    check(target.observe(elsewhere,true,310000000,0,{},.5,true,2)==Guard::State::Waiting &&
          target.observe(elsewhere,true,310000000,0,{},.5,true,2)==Guard::State::Waiting,
          "a one-frame miss and duplicate cannot end smart sustained fire");
    check(target.observe(present,true,320000000,0,{},.5,true,2)==Guard::State::Present,
          "the matching box cancels a one-frame miss");
    check(target.observe(elsewhere,true,330000000,0,{},.5,true,2)==Guard::State::Waiting &&
          target.observe(elsewhere,true,340000000,0,{},.5,true,2)==Guard::State::Lost &&
          fire.endTarget(340), "two distinct misses release the original target");
    check(!fire.tick({true,true,9,379,true},true,0,25,0,0,0,0,0).press_left &&
          fire.tick({true,true,9,380,true},true,0,25,0,0,0,0,0).press_left,
          "a replacement target cannot reduce sustained fire to rapid pulses");
}

void sustainedTargetLossWorkflow(boss::AmFireMode mode, int scopeMode,
                                bool targetDrivenWorkflow, int graceMs) {
    using Guard = boss::PostShotTargetGuard;
    boss::AmTriggerFsm fire;
    boss::ScopeController scope(true);
    Guard guard;
    fire.configure(mode, graceMs);
    scope.tick(true, true, scopeMode, 30, 100);
    scope.tick(true, true, scopeMode, 30, 150);
    check(scope.ready(true, scopeMode, 30, 150), "scope is ready before the sustained shot");
    check(fire.tick({true, true, 7, 150, true}, true, 0, 20, 120, 0, 0, 0, 0).press_left,
          "workflow starts with one sustained press");
    fire.confirmPress(150);
    guard.arm(1, {100, 100, 20, 40}, 150000000);

    const bool timed = mode == boss::AmFireMode::Continuous;
    int releases = 0;
    int extraPresses = 0;
    for (int now : {170, 190, 500, 1170, 5000}) {
        if (fire.releaseIfDue(now)) ++releases;
        const auto state = guard.observe({}, true, int64_t(now) * 1000000,
            graceMs, {}, .5, targetDrivenWorkflow || !fire.continuousActive());
        if (state == Guard::State::Lost) {
            if (fire.endTarget(now)) ++releases;
            scope.forceRelease();
            guard.reset();
            continue;
        }
        if (state == Guard::State::Waiting) continue;
        const bool scopeZone = fire.holdZoneOnBriefMiss(false, -1, now, graceMs);
        scope.tick(scopeZone, true, scopeMode, 30, now);
        const auto action = fire.tick({false, scope.ready(true, scopeMode, 30, now), -1, now, false},
            true, 0, 20, 120, 0, 0, 0, 0);
        if (action.release_left) ++releases;
        if (action.press_left) ++extraPresses;
    }
    if (timed) {
        check(!fire.pressed() && releases == 1 && fire.started(),
              "ordinary continuous releases once and stays consumed while the hotkey is held");
    } else {
        check(!fire.pressed() && releases == 1,
              "smart continuous and flash workflows still end on confirmed target loss");
    }
    check(extraPresses == 0, "missing targets never cause repeated press commands");
    scope.forceRelease();
    check(!fire.pressed() && !scope.engaged(), "deactivation releases the complete workflow");
}

struct FaultyMouse {
    bool held = false;
    bool failUp = false;
    bool failDownAck = false;
    int downs = 0;
    int ups = 0;
    bool pressLeftButton() { ++downs; held = true; return !failDownAck; }
    bool releaseLeftButton() { ++ups; if (failUp) return false; held = false; return true; }
};

void releaseFailureRecovery() {
    boss::TriggerLeftOutput output;
    FaultyMouse mouse;
    check(output.press(mouse) && mouse.held, "fault scenario begins with an accepted press");
    mouse.failUp = true;
    check(!output.release(mouse) && output.pending() && mouse.held,
          "failed up remains pending independently of trigger reset");
    for (int attempt = 0; attempt < 3; ++attempt) {
        check(!output.retry(mouse), "failed release is retried without losing pending state");
        check(!output.press(mouse) && mouse.downs == 1,
              "new down cannot hide an unconfirmed up");
    }
    mouse.failUp = false;
    check(output.retry(mouse) && !output.pending() && !mouse.held,
          "recovered transport releases without another hotkey activation");
    const int ups = mouse.ups;
    output.retry(mouse);
    check(mouse.ups == ups, "completed release is not sent repeatedly");
    check(output.press(mouse) && mouse.downs == 2, "same hotkey cycle can click after recovery");
    output.release(mouse);

    mouse.failDownAck = true;
    check(!output.press(mouse) && mouse.held && output.pending(),
          "failed down acknowledgement is reconciled even if hardware received it");
    check(!output.press(mouse), "uncertain down cannot become a latched automatic press");
    check(output.retry(mouse) && !mouse.held, "cleanup cancels an uncertain down");
    mouse.failDownAck = false;
    check(output.press(mouse), "next click recovers from a failed down acknowledgement");
    output.release(mouse);
}

void pausedClickRelease(boss::AmFireMode mode) {
    using Guard = boss::PostShotTargetGuard;
    boss::AmTriggerFsm fire;
    Guard guard;
    fire.configure(mode, 1000);
    check(fire.tick({true, true, 7, 100, true}, false, 0, 20, 100, 0, 0, 0, 0).press_left,
          "paused-target scenario begins with a click");
    guard.arm(1, {100, 100, 20, 40}, 100000000);
    check(guard.observe({}, true, 110000000, 1000, {}, .5) == Guard::State::Waiting,
          "target-loss confirmation is still waiting");
    check(!fire.releaseIfDue(119), "maintenance respects configured click duration");
    check(fire.releaseIfDue(120) && !fire.pressed(),
          "click releases on deadline while target confirmation skips ordinary ticks");
    check(!fire.releaseIfDue(500), "maintenance never presses again on a stale image");
    check(guard.observe({{{100, 100, 20, 40}, 1, .9}}, true, 510000000, 1000, {}, .5)
              == Guard::State::Present, "target returns before loss is confirmed");
    check(fire.tick({true, true, 7, 510, true}, false, 0, 20, 100, 0, 0, 0, 0).press_left,
          "clicking resumes without releasing and pressing the hotkey");
    fire.releaseIfDue(531);
    fire.restartCooldown(600);
    check(!fire.tick({true, true, 7, 699, true}, false, 0, 20, 100, 0, 0, 0, 0).press_left,
          "cooldown restarts from the successfully retried release");
    check(fire.tick({true, true, 7, 700, true}, false, 0, 20, 100, 0, 0, 0, 0).press_left,
          "full release-to-press interval survives transport recovery");
}

void acknowledgedClickTiming() {
    boss::AmTriggerFsm fire;
    fire.configure(boss::AmFireMode::Burst, 1000);
    auto tick = [&](int64_t ms, bool zone, int hold = 1000) {
        return fire.tick({zone, true, zone ? 7 : -1, ms, zone},
                         false, 70, hold, 1000, 0, 0, 0, 0);
    };
    check(!tick(100, false).press_left && !fire.acceptedClick(), "empty frame cannot latch clicks");
    check(!tick(110, true).press_left && !tick(179, true).press_left, "first shot waits only for the starting delay");
    check(tick(180, true).press_left && !fire.acceptedClick(), "unconfirmed first press cannot latch clicks");
    fire.confirmPress(185);
    check(fire.acceptedClick(), "a successful first press can latch clicks");
    check(!tick(200, false).release_left && !fire.releaseIfDue(1184), "1000 ms hold survives an off-zone frame");
    check(fire.releaseIfDue(1185), "hold expires 1000 ms after driver acceptance");
    fire.restartCooldown(1191);
    check(!tick(2190, fire.acceptedClick()).press_left, "latch waits through the full configured gap");
    check(tick(2191, fire.acceptedClick(), 20).press_left, "latch can repeat with no target at the next deadline");
    fire.confirmPress(2191);
    check(fire.reset() && !fire.acceptedClick(), "hotkey release ends the active pulse and clears the latch");

    tick(3000, true, 20);
    check(tick(3070, true, 20).press_left, "fresh target starts a new cycle after deactivation");
    fire.confirmPress(3070);
    fire.releaseIfDue(3090);
    check(!fire.endTarget(3100) && !fire.acceptedClick(), "confirmed loss ends the cycle even between clicks");
    check(!tick(4089, true, 20).press_left, "a replacement target cannot bypass physical cooldown");
    check(!tick(4090, true, 20).press_left && !tick(4159, true, 20).press_left,
          "replacement target has its own starting wait after cooldown");
    check(tick(4160, true, 20).press_left, "replacement target is eligible after both deadlines");
}

void maintenanceWithoutObservations() {
    using namespace std::chrono;
    std::atomic<int> observations{0};
    std::promise<void> released;
    auto done = released.get_future();
    std::promise<void> observed;
    auto updated = observed.get_future();
    const auto started = steady_clock::now();
    boss::AmTriggerFsm fire;
    boss::TriggerLeftOutput output;
    FaultyMouse mouse;
    fire.configure(boss::AmFireMode::SmartClick, 20);
    fire.tick({true, true, 7, 100, true}, false, 0, 20, 100, 0, 0, 0, 0);
    output.press(mouse);
    {
        runtime::LatestControlWorker worker([&] {
            if (++observations == 1) observed.set_value();
        }, [&] {
            const auto now = 100 + duration_cast<milliseconds>(steady_clock::now() - started).count();
            if (fire.releaseIfDue(now)) {
                mouse.failUp = true;
                output.release(mouse);
            } else if (output.pending()) {
                if (now >= 150) mouse.failUp = false;
                if (output.retry(mouse)) {
                    fire.restartCooldown(now);
                    released.set_value();
                }
            }
        });
        check(done.wait_for(seconds(2)) == std::future_status::ready,
              "click release failure recovers even when no detection is published");
        check(observations == 0, "maintenance never creates a synthetic detection update");
        worker.notify();
        check(updated.wait_for(seconds(2)) == std::future_status::ready,
              "real detection updates resume after idle maintenance");
    }
    check(!mouse.held && !output.pending() && mouse.downs == 1,
          "idle maintenance reconciles left-up without repeating left-down");
    check(!fire.pressed() && fire.phase() == boss::TriggerPhase::Cooldown,
          "idle maintenance only releases the existing click");
    for (auto mode : {boss::AmFireMode::Continuous, boss::AmFireMode::SmartContinuous}) {
        fire.reset();
        fire.configure(mode, 20);
        fire.tick({true, true, 7, 100, true}, true, 0, 20, 100, 0, 0, 0, 0);
        const bool timed = mode == boss::AmFireMode::Continuous;
        check(fire.releaseIfDue(10000) == timed && fire.pressed() != timed,
              "idle maintenance releases timed continuous while preserving smart continuous");
    }
}
}

int main() {
    for (auto mode : {boss::AmFireMode::SmartClick, boss::AmFireMode::Burst}) {
        repeatedStopPreparation(mode);
        targetLossCooldown(mode);
        pausedClickRelease(mode);
    }
    unchangedModeRules();
    smartTriggerTransitions();
    acknowledgedClickTiming();
    releaseFailureRecovery();
    maintenanceWithoutObservations();
    for (auto mode : {boss::AmFireMode::Continuous, boss::AmFireMode::SmartContinuous})
        for (int scopeMode : {0, 1, 2})
            for (bool targetDriven : {false, true})
                for (int graceMs : {0, 20, 1000})
                    sustainedTargetLossWorkflow(mode, scopeMode, targetDriven, graceMs);
    if (failures) return 1;
    std::cout << "PASS per-shot stop preparation, loss cooldown, sustained modes, release failure recovery and idle maintenance\n";
}
