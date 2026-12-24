#include "hid_cadence.h"
uint32_t hid_interval_us(uint8_t speed,uint8_t interval)
{
    if(!interval || speed>2u) { return 0; }
    if(speed==2u) { return interval<=16u ? (125u<<(interval-1u)) : 0u; }
    return (uint32_t)interval*1000u;
}
uint8_t hid_timer_plan(uint32_t timer_hz,uint32_t period_us,hid_timer_plan_t *out)
{
    uint32_t tick_us,divider,count;
    if(!out || !period_us || timer_hz<1000000u || timer_hz%1000000u) { return 0; }
    tick_us=period_us<=65536u?1u:100u;
    divider=(timer_hz/1000000u)*tick_us;
    count=(period_us+tick_us-1u)/tick_us;
    if(!divider || divider>65536u || !count || count>65536u) { return 0; }
    out->prescaler=(uint16_t)(divider-1u);out->reload=(uint16_t)(count-1u);
    out->period_us=count*tick_us;return 1;
}
