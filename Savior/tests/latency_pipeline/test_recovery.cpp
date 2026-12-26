#include "capture/capture_recovery.h"
#include "janus/janus_proto.h"
#include <cassert>
#include <cstdio>
#include <cstring>

int16_t axis(const uint8_t* p) { return static_cast<int16_t>(janus::getU16(p)); }
int main() {
    using namespace std::chrono_literals;
    using Recovery = capture::FrameRecovery;
    const auto start = Recovery::Clock::time_point{};
    Recovery recovery(start);
    assert(!recovery.shouldReopen(start+4999ms,240));
    assert(recovery.shouldReopen(start+5000ms,240));
    recovery.reset(start+6s);
    assert(!recovery.shouldReopen(start+10s,240));
    recovery.received(start+10s);
    assert(!recovery.shouldReopen(start+11999ms,240));
    assert(recovery.shouldReopen(start+12s,240));
    recovery.received(start+11999ms);
    assert(!recovery.shouldReopen(start+12s,240));
    assert(!recovery.shouldReopen(start+15998ms,1));
    assert(recovery.shouldReopen(start+15999ms,1));
    // Recovery of repeated stalls must start a fresh first-frame deadline.
    for(int i=0;i<3;i++) {
        const auto opened=start+20s+i*10s;
        recovery.reset(opened);
        assert(!recovery.hasDelivered());
        assert(!recovery.shouldReopen(opened+4s,0));
        recovery.received(opened+4500ms);
        assert(recovery.hasDelivered());
        assert(recovery.shouldReopen(opened+6500ms,0));
    }
    puts("Capture recovery: first-frame, stalled running driver, recovery reset, transient gaps and low-FPS cases passed");

    unsigned cases=0;
    for(unsigned extended=0;extended<2;extended++) for(unsigned compensation:{0u,8u,35u,100u})
    for(unsigned curve=0;curve<2;curve++) for(unsigned smooth:{0u,8u}) {
        auto config=janus::defaultGamepad();
        gp_set_parameter(config.data(),GP_DEADZONE,compensation);
        config[GP_CURVE]=static_cast<uint8_t>(curve);
        config[GP_MOUSE_SMOOTH]=static_cast<uint8_t>(smooth);
        config[GP_SWAP_KEY]=0x41;config[GP_SWAP_MOUSE]=0;
        config[GP_RETURN_MS]=0;
        if(!extended) { config[GP_AXIS_SCHEMA]=0;std::memset(config.data()+GP_RIGHT_INPUTS,0,4); }
        uint8_t wire[GP_WIRE_BYTES],decoded[GP_CONFIG_BYTES];
        assert(gp_encode(config.data(),wire,1)==GP_WIRE_BYTES);
        assert(gp_decode(wire,GP_WIRE_BYTES,decoded));
        assert(gp_parameter(decoded,GP_DEADZONE)==compensation);
        gp_mapper_t before{},after{};gp_input_t input{};uint8_t r1[GP_REPORT_BYTES],r2[GP_REPORT_BYTES];
        input.dx=3;input.dy=-2;
        gp_map(&before,decoded,&input,100,r1);
        input.keys[0]=0x41; // The real toggle path, rather than assigning swapped.
        gp_map(&after,decoded,&input,100,r2);
        assert(after.swapped==1);
        assert(axis(r1+10)==axis(r2+6) && axis(r1+12)==axis(r2+8));
        const auto expectedX=axis(r1+10),expectedY=axis(r1+12);
        assert(!axis(r1+6) && !axis(r1+8) && !axis(r2+10) && !axis(r2+12));
        input={};
        gp_map(&before,decoded,&input,120,r1);gp_map(&after,decoded,&input,120,r2);
        assert(!axis(r1+10) && !axis(r1+12) && !axis(r2+6) && !axis(r2+8));
        // A deliberately small keyboard walk output must not inherit mouse compensation.
        decoded[GP_WALK_KEY]=0x06;decoded[GP_WALK_PERCENT]=1;
        input.keys[0]=decoded[GP_FORWARD];input.keys[1]=0x06;
        gp_map(&before,decoded,&input,130,r1);gp_map(&after,decoded,&input,130,r2);
        assert(axis(r1+8)==327 && axis(r2+12)==327);
        assert(!axis(r1+10) && !axis(r2+6));
        input={};input.keys[0]=0x41;input.dx=3;input.dy=-2;
        gp_map(&after,decoded,&input,150,r2);
        assert(!after.swapped && axis(r2+10)==expectedX && axis(r2+12)==expectedY);
        assert(!axis(r2+6) && !axis(r2+8));
        cases++;
    }
    printf("Gamepad startup compensation: %u wire/layout/curve/smoothing cases passed; mouse follows swap, keyboard untouched, idle neutral\n",cases);
}
