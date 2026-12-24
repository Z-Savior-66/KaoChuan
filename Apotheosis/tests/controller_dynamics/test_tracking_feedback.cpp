#include "control/recovered_pid.h"
#include "control/smith_lead.h"
#include <cmath>
#include <cstdlib>
#include <iostream>
using namespace control;
void near(double actual,double expected) { if(std::abs(actual-expected)>1e-5) std::abort(); }
int main() {
    // Legacy FF keeps its per-update strength at every control interval/gain.
    for(double dt : {.002,.004,.008}) for(float gain : {.45f,.91f,1.82f}) {
        RecoveredPidConfig config;
        config.kpX=config.kpY=config.kiX=config.kiY=config.kdX=config.kdY=0;
        config.feedforwardX=2; config.motionPixelsPerCountX=gain;
        RecoveredPid pid; pid.setConfig(config);
        near(pid.update({}, {10,0},dt).feedforward.x,20);
    }
    SmithLead smith;
    near(smith.update({600,0},{20,0},0,.01).norm(),0);
    near(smith.update({}, {20,0},.02,.01).norm(),0);
    smith.reset();
    for(int i=0;i<300;++i) smith.update({600,0},{20,0},.02,.01);
    near(smith.update({600,0},{20,0},.02,.01).x,12);
    near(smith.update({600,0},{-20,0},.02,.01).x,0);
    std::cout << "PASS legacy FF scaling and Smith handback\n";
}