#ifndef JANUS_HID_CADENCE_H
#define JANUS_HID_CADENCE_H
#include <stdint.h>
typedef struct { uint16_t prescaler, reload; uint32_t period_us; } hid_timer_plan_t;
/* Speed values match the WCH host stack: low=0, full=1, high=2. */
uint32_t hid_interval_us(uint8_t speed, uint8_t interval);
uint8_t hid_timer_plan(uint32_t timer_hz, uint32_t period_us, hid_timer_plan_t *out);
#endif
