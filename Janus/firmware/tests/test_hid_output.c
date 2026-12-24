#include "hid_output.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct
{
    uint8_t mouse_ready, keyboard_ready, fail_mouse, fail_keyboard;
    int32_t x, y, wheel;
    unsigned mouse_count, key_count;
    uint8_t keyboard[8], buttons;
    int16_t path[20000][2];
    unsigned path_count;
    uint8_t boot;
} sink_t;

static int ready(void *context, uint8_t ep)
{
    sink_t *sink = context;
    return ep == 2u ? sink->mouse_ready : sink->keyboard_ready;
}

static int send_report(void *context, uint8_t ep, const uint8_t *data, uint16_t len)
{
    sink_t *sink = context;
    if (ep == 2u)
    {
        int16_t x, y;
        int8_t wheel;
        assert(len == (sink->boot ? 3u : 6u));
        if (sink->fail_mouse) { return 0; }
        x = sink->boot ? (int8_t)data[1] : (int16_t)(data[1]|((uint16_t)data[2]<<8));
        y = sink->boot ? (int8_t)data[2] : (int16_t)(data[3]|((uint16_t)data[4]<<8));
        wheel = sink->boot ? 0 : (int8_t)data[5];
        assert(wheel >= -127);
        sink->x += x; sink->y += y; sink->wheel += wheel;
        sink->buttons = data[0]; sink->mouse_count++;
        if ((x || y) && sink->path_count < 20000u)
        {
            sink->path[sink->path_count][0] = x;
            sink->path[sink->path_count++][1] = y;
        }
    }
    else
    {
        assert(ep == 1u && len == 8u);
        if (sink->fail_keyboard) { return 0; }
        memcpy(sink->keyboard, data, 8u); sink->key_count++;
    }
    return 1;
}

static sink_t sink;
static hid_output_t output;
static hid_output_io_t io = { &sink, ready, send_report };
static void reset(void)
{
    state_init(); hid_output_init(&output); memset(&sink, 0, sizeof(sink));
    sink.mouse_ready = sink.keyboard_ready = 1u;
}
static void tick(void) { hid_output_tick(&output, &io, sink.boot); }
static void drain(void)
{
    unsigned i;
    sink.mouse_ready = sink.keyboard_ready = 1u;
    sink.fail_mouse = sink.fail_keyboard = 0u;
    for (i = 0; i < 2000u; i++) { tick(); }
    assert(g_real.acc_dx == 0 && g_real.acc_dy == 0 && g_real.acc_wheel == 0);
    assert(g_inj.queue_dx == 0 && g_inj.queue_dy == 0 && g_inj.acc_wheel == 0);
    assert(g_inj.raw_dx == 0 && g_inj.raw_dy == 0 && state_inj_pending_segments() == 0);
}

int main(void)
{
    state_init();assert(hid_output_fast_allowed(MODE_PERF));assert(!hid_output_fast_allowed(MODE_PASSTHROUGH));
    g_cfg.smooth_on=1;assert(!hid_output_fast_allowed(MODE_PERF));g_cfg.smooth_on=0;
    g_inj.seg_head=1;assert(!hid_output_fast_allowed(MODE_PERF));g_inj.seg_head=0;
    g_inj.silent_phase=1;assert(!hid_output_fast_allowed(MODE_PERF));g_inj.silent_phase=0;
    unsigned i;
    reset();
    state_real_add_move(1200, -950, 1); state_inj_add_move(1800, -2000);
    sink.mouse_ready = 0u;
    for (i = 0; i < 100; i++) { tick(); }
    assert(g_real.acc_dx == 1200 && g_inj.queue_dx == 1800 && sink.x == 0);
    drain(); assert(sink.x == 3000 && sink.y == -2950 && sink.wheel == 1);
    puts("PASS: busy endpoint preserves all real/injected movement; 16-bit reports conserve totals");

    reset();
    for (i=0;i<1000u;i++){state_real_add_move(200,-300,0);tick();}
    assert(sink.x==200000 && sink.y==-300000 && !g_real.acc_dx && !g_real.acc_dy);
    reset();sink.boot=1;
    state_real_set_buttons(31);state_real_add_move(200,-300,0);tick();
    assert(sink.x==127 && sink.y==-127 && sink.buttons==7 && g_real.acc_dx==73);
    drain();assert(sink.x==200 && sink.y==-300);

    reset(); sink.fail_mouse = 1u;
    state_real_add_move(300, -250, 2); state_inj_add_raw_move(50, 70);
    tick(); assert(g_real.acc_dx == 300 && g_inj.raw_dx == 50);
    drain(); assert(sink.x == 350 && sink.y == -180 && sink.wheel == 2);
    puts("PASS: submission failure rolls back exact source components");

    reset(); sink.mouse_ready = 0u; sink.keyboard_ready = 0u;
    { uint8_t keys[6] = {4}; state_inj_set_keyboard(2u, keys); }
    tick(); assert(sink.key_count == 0);
    sink.keyboard_ready = 1u; sink.fail_keyboard = 1u; tick(); assert(sink.key_count == 0);
    sink.fail_keyboard = 0u; tick(); assert(sink.key_count == 1 && sink.keyboard[0] == 2 && sink.keyboard[2] == 4);
    sink.keyboard_ready = 0u; state_inj_panic(); tick(); assert(sink.key_count == 1);
    sink.keyboard_ready = 1u; tick(); assert(sink.key_count == 2 && sink.keyboard[0] == 0 && sink.keyboard[2] == 0);
    puts("PASS: keyboard press/release retries independently while mouse endpoint stays busy");

    reset(); state_set_smooth(1,8,8); state_inj_add_move(80,0); state_inj_add_raw_move(20,0);
    tick(); assert(sink.x == 30 && g_inj.raw_dx == 0 && g_inj.queue_dx == 70);
    drain(); assert(sink.x == 100);
    puts("PASS: MOVE_RAW bypasses smoothing; smooth plus RAW totals are conserved");

    reset(); sink.boot=1;state_inj_add_segment(300,0); state_inj_add_segment(-300,0); state_inj_add_segment(0,300);
    drain(); assert(sink.x == 0 && sink.y == 300 && sink.path_count == 9);
    for (i=0;i<3;i++) assert(sink.path[i][0]>0 && sink.path[i][1]==0);
    for (i=3;i<6;i++) assert(sink.path[i][0]<0 && sink.path[i][1]==0);
    for (i=6;i<9;i++) assert(sink.path[i][0]==0 && sink.path[i][1]>0);
    puts("PASS: large batch segments remain ordered across multiple USB reports");

    reset(); sink.boot=1;state_inj_add_raw_move(500,0); tick(); assert(sink.x == 127);
    state_inj_cancel_move(); drain(); assert(sink.x == 127);
    puts("PASS: cancel clears unsent RAW movement without hidden output residue");

    reset();
    {
        uint32_t random = 0x12345678u;
        int32_t expected_x=0, expected_y=0;
        for (i=0;i<5000u;i++)
        {
            int16_t x,y;
            random=random*1664525u+1013904223u; x=(int16_t)((random>>16)%601u)-300;
            random=random*1664525u+1013904223u; y=(int16_t)((random>>16)%601u)-300;
            if (i%3u==0u) state_real_add_move(x,y,0);
            else if(i%3u==1u) state_inj_add_move(x,y);
            else state_inj_add_raw_move(x,y);
            expected_x+=x; expected_y+=y;
            sink.mouse_ready=(uint8_t)(i%4u!=0u); sink.fail_mouse=(uint8_t)(i%13u==0u);
            tick();
        }
        drain(); assert(sink.x==expected_x && sink.y==expected_y);
    }
    puts("PASS: 5000 deterministic mixed-source events survive intermittent backpressure/failures");
    reset();
    { uint8_t keys[6]={4}; state_real_set_keyboard(2u,keys); state_mask_set_key(0xE1u,1u); tick();
      assert(sink.keyboard[0]==0 && state_real_kbd_mod()==2u);
      state_set_pass_mode(PASS_OFF); tick(); assert(sink.keyboard[2]==0 && state_real_kbd_keys()[0]==4u);
      state_set_pass_mode(PASS_BOTH); tick(); assert(sink.keyboard[2]==4u); }
    puts("PASS: modifier mask/pass mode filter output while preserving physical readback");
    return 0;
}
