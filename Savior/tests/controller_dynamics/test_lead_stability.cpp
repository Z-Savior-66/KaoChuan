#include "control/lead_error_builder.h"
#include <cmath>
#include <cstdlib>
#include <iostream>
using namespace control;

void check(bool ok, const char* message) {
    if (!ok) { std::cerr << "FAIL " << message << '\n'; std::exit(1); }
}
struct Replay {
    RecoveredPid pid;
    LeadErrorBuilder builder;
    double dt, center = 0;
    int64_t stamp = 1000000;
    explicit Replay(int fps) : dt(1. / fps) {
        RecoveredPidConfig p;
        p.kpX = 1; p.kiX = p.kiY = p.kdX = p.kdY = 0;
        p.deadzoneX = p.deadzoneY = 0; p.leadHalfBox = 1;
        p.motionPixelsPerCountX = 1; p.smoothMaxPixel = 100;
        p.feedforwardX = .1f;
        pid.setConfig(p);
    }
    LeadErrorBuilder::Result step(double speed, double baseError = 0, double ff = 0) {
        center += speed * dt; stamp += int64_t(std::llround(dt * 1e6));
        auto result = builder.update(center, 0, 80, stamp, dt, dt, true,
                                     {baseError, 0}, {ff, 0}, pid);
        pid.update({baseError + result.applied, 0}, {ff, 0}, dt);
        return result;
    }
    double establish(double speed = 240) {
        LeadErrorBuilder::Result r;
        for (int i = 0; i < 30; ++i) r = step(speed);
        check(r.applied > .5, "moving target must establish lead before the disturbance");
        return r.applied;
    }
};

int main() {
    for (int fps : {120, 240, 480}) {
        for (bool ffPulse : {false, true}) {
            Replay r(fps);
            const double lead = r.establish();
            // A short pulse supplies the complete tracking correction through
            // P or FF. The moving target has neither slowed down nor reversed.
            LeadErrorBuilder::Result out;
            for (int i = 0; i < std::max(1, int(.012 / r.dt)); ++i) {
                out = r.step(240, ffPulse ? 0 : lead, ffPulse ? 240 * r.dt * 3 / .1 : 0);
                check(std::abs(out.applied - lead) < .003,
                      "brief P/FF surplus must not retract established lead");
            }
            for (int i = 0; i < 12; ++i) {
                out = r.step(240);
                check(std::abs(out.applied - lead) < .003, "same-direction recovery must not rebuild lead from zero");
            }
            // A real sustained reduction in required lead must still be honored.
            double elapsed = 0;
            do { out = r.step(240, lead); elapsed += r.dt; } while (out.applied > .01 && elapsed < .1);
            check(out.applied < .01 && elapsed <= .05, "sustained surplus must release lead within 50ms");
        }
        for (double glitch : {0., -240.}) {
            Replay r(fps); const double lead = r.establish();
            check(std::abs(r.step(glitch).applied - lead) < .003,
                  "one quiet/opposite observation must not discard the moving target's lead");
            for (int i = 0; i < 8; ++i) {
                const auto out = r.step(240);
                if (out.applied <= lead * .8)
                    std::cerr << "fps=" << fps << " glitch=" << glitch << " recovery=" << i << " lead=" << lead << " actual=" << out.applied << '\n';
                check(out.applied > lead * .8, "single motion outlier must not cause a later collapse");
            }
        }
        for (double maneuver : {0., -240.}) {
            Replay r(fps); r.establish();
            LeadErrorBuilder::Result out;
            double elapsed = 0;
            do { out = r.step(maneuver); elapsed += r.dt; } while (out.applied > .01 && elapsed < .1);
            check(out.applied <= .01 && elapsed <= .03, "real stop/reversal must clear old lead within 30ms");
            for (int i = 0; i < int(.06 / r.dt) + 1; ++i) out = r.step(maneuver);
            check(maneuver == 0 ? std::abs(out.applied) < .01 : out.applied < -.5,
                  "stopped target must stay settled; reversed target must acquire the new direction");
        }
        {
            Replay r(fps); r.establish();
            LeadErrorBuilder::Result out;
            for (int i = 0; i < int(.08 / r.dt) + 1; ++i) out = r.step(i % 2 ? 240 : -240);
            check(std::abs(out.applied) < .01, "unresolved alternating motion cannot hold old lead indefinitely");
        }
        {
            Replay r(fps); const double lead = r.establish();
            LeadErrorBuilder::Result out;
            for (int i = 0; i < int(.06 / r.dt) + 1; ++i) out = r.step(120);
            check(out.applied < lead * .6 && out.applied > 0, "real deceleration must reduce the lead demand");
            check(r.builder.update(r.center, 0, 80, r.stamp + 1, r.dt, r.dt, false, {}, {}, r.pid).applied == 0,
                  "lost observations must still clear lead immediately");
        }
    }
    for (int fps : {30, 60}) {
        Replay r(fps); r.establish();
        LeadErrorBuilder::Result out;
        for (int i = 0; i < int(.35 / r.dt) + 1; ++i) out = r.step(i % 2 ? 240 : -240);
        check(std::abs(out.applied) < .01, "uncertainty timeout must remain reachable at low FPS");
    }
    std::cout << "PASS lead holds through isolated P/FF and motion glitches; timed release, stop, reversal, deceleration and unchanged loss reset at 120/240/480 FPS\n";
}
