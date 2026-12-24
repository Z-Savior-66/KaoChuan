#ifndef JANUS_HID_OUTPUT_H
#define JANUS_HID_OUTPUT_H
#include "state.h"
/** Early service must not advance smoothed/batched/silent trajectories. */
uint8_t hid_output_fast_allowed(uint8_t mode);
typedef struct
{
    uint8_t keyboard[8], keyboard_valid, last_buttons;
} hid_output_t;
typedef struct
{
    void *context;
    int (*ready)(void *, uint8_t endpoint);
    int (*send)(void *, uint8_t endpoint, const uint8_t *, uint16_t);
} hid_output_io_t;
typedef struct
{
    uint8_t mouse_sent, keyboard_sent, real_move, injected_move, buttons_changed;
} hid_output_result_t;
void hid_output_init(hid_output_t *output);
hid_output_result_t hid_output_tick(hid_output_t *output, const hid_output_io_t *io, uint8_t boot_mouse);
#endif
