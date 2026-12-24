#include "hid_output.h"
#include "hid_diag.h"
#include <string.h>
uint8_t hid_output_fast_allowed(uint8_t mode)
{
    return (uint8_t)(mode==MODE_PERF && !g_cfg.smooth_on &&
        g_inj.seg_head==g_inj.seg_tail && !g_inj.silent_phase);
}

void hid_output_init(hid_output_t *output)
{
    memset(output, 0, sizeof(*output));
}

hid_output_result_t hid_output_tick(hid_output_t *output, const hid_output_io_t *io, uint8_t boot_mouse)
{
    state_out_t state;
    hid_output_result_t result = {0};
    uint8_t mouse[6], keyboard[8];
    memset(&state, 0, sizeof(state));
    if (io->ready(io->context, 2u))
    {
        state_take_output_limited(&state, state_now_ms(), boot_mouse ? 127 : 32767);
        mouse[0] = boot_mouse ? (uint8_t)(state.btn_mask & 7u) : state.btn_mask;
        mouse[1] = (uint8_t)state.dx;
        if(boot_mouse) {
            mouse[2] = (uint8_t)state.dy;
        } else {
            mouse[2] = (uint8_t)((uint16_t)state.dx >> 8);
            mouse[3] = (uint8_t)state.dy;
            mouse[4] = (uint8_t)((uint16_t)state.dy >> 8);
            mouse[5] = (uint8_t)state.wheel;
        }
        if (io->send(io->context, 2u, mouse, boot_mouse ? 3u : sizeof(mouse)))
        {
            result.mouse_sent = 1u;
            hid_diag_output(0,1,(uint8_t)(g_real.acc_dx || g_real.acc_dy || g_real.acc_wheel));
            result.buttons_changed = (uint8_t)(state.btn_mask != output->last_buttons);
            output->last_buttons = state.btn_mask;
            if (state.dx || state.dy || state.wheel)
            {
                result.real_move = (uint8_t)(state.real_dx || state.real_dy || state.real_wheel);
                result.injected_move = (uint8_t)(state.inj_dx || state.inj_dy || state.raw_dx || state.raw_dy || state.inj_wheel);
            }
        }
        else
        {
            state_restore_mouse_output(&state);
            hid_diag_output(0,2,1);
        }
    }
    else hid_diag_output(0,0,1);
    state_peek_keyboard(&state);
    keyboard[0] = state.kbd_mod;
    keyboard[1] = 0u;
    memcpy(keyboard + 2u, state.kbd_keys, 6u);
    if ((!output->keyboard_valid || memcmp(output->keyboard, keyboard, 8u) != 0) &&
        io->ready(io->context, 1u) && io->send(io->context, 1u, keyboard, 8u))
    {
        memcpy(output->keyboard, keyboard, 8u);
        output->keyboard_valid = 1u;
        result.keyboard_sent = 1u;
        hid_diag_output(1,1,0);
    }
    else if(output->keyboard_valid && !memcmp(output->keyboard,keyboard,8u))hid_diag_output(1,1,0);
    return result;
}
