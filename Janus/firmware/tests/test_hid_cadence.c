#include "hid_cadence.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
    hid_timer_plan_t plan;unsigned interval;
    assert(hid_interval_us(1,1)==1000 && hid_interval_us(2,1)==125);
    assert(hid_interval_us(1,10)==10000 && hid_interval_us(2,4)==1000);
    for(interval=1;interval<=16;interval++) {
        uint32_t period=hid_interval_us(2,(uint8_t)interval);
        assert(hid_timer_plan(200000000,period,&plan));
        assert((uint64_t)(plan.prescaler+1u)*(plan.reload+1u)*1000000u/200000000u==period);
    }
    assert(hid_timer_plan(200000000,125,&plan));assert(plan.prescaler==199 && plan.reload==124);
    assert(hid_timer_plan(200000000,1000,&plan));assert(plan.reload==999);
    assert(!hid_interval_us(2,17) && !hid_interval_us(1,0));
    assert(!hid_timer_plan(0,1000,&plan) && !hid_timer_plan(200000000,0,&plan));
    puts("PASS: bus-speed timing and full-range timer periods have no double prescaling or wrap");return 0;
}
