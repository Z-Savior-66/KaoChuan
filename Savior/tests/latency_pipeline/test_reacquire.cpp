#include "control/recovered_aim_controller.h"
#include <cassert>
#include <cstdio>
#include <cmath>
using namespace control;

static void scenario(bool validEmptyFrames, bool missingCrosshair, double dt) {
    ControllerConfig config;
    config.frameWidth=config.frameHeight=config.fovWidth=config.fovHeight=640;
    config.buckets.byClassId={Bucket::Aim};
    RecoveredPidConfig pid;
    pid.kpX=pid.kpY=.6f;pid.kiX=pid.kiY=pid.kdX=pid.kdY=0;
    pid.feedforwardX=pid.feedforwardY=0;pid.deadzoneX=pid.deadzoneY=0;
    RecoveredAimController controller;controller.setConfig(config,pid);
    ControlInput input;input.cross={320,320};input.dtSec=input.trackingDtSec=dt;
    const auto tick=[&] {
        ++input.frameIndex;input.observationTimeUs+=int64_t(std::lround(dt*1e6));
        input.nowUs=input.observationTimeUs;return controller.update(input);
    };
    for(int round=0;round<5;round++) {
        input.detectionFresh=true;input.detectionFrameFresh=true;input.crosshairFresh=true;
        input.candidates={{{round%2?200.:420.,300,20,40},0,.99}};
        unsigned waited=0;auto output=tick();
        while(!output.hasTarget && waited<4) {++waited;output=tick();}
        assert(output.hasTarget && (output.counts.x || output.counts.y));
        assert(waited==(round>0 && !validEmptyFrames?2u:0u));
        printf("%s %.0fHz round=%d extra_results=%u\n",validEmptyFrames?"fixed":"old contract",1/dt,round+1,waited);
        input.candidates.clear();input.detectionFresh=false;
        input.detectionFrameFresh=validEmptyFrames;input.crosshairFresh=!missingCrosshair;
        for(int frame=0;frame<8;frame++) {
            output=tick();assert(!output.hasTarget && !output.counts.x && !output.counts.y);
        }
    }
}
int main() {
    for(double dt:{1./60,1./240}) {
        scenario(false,false,dt);
        scenario(true,false,dt);
        scenario(true,true,dt);
    }
    puts("Repeated-target regression: old empty-as-stale contract reproduces 2 extra results after the first target; fixed contract adds 0, including blank-image crosshair loss");
}
