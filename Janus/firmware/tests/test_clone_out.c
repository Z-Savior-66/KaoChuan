#include "clone_out.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static unsigned count;static uint8_t error,received[512];
static uint8_t send(uint8_t device,uint8_t ep,uint8_t *data,uint16_t length)
{assert(device==2 && ep==5);count++;memcpy(received,data,length);return error;}
int main(void)
{
 clone_ctx_t clone={0};uint8_t data[64];memset(data,0xAB,64);
 clone.ep_count=1;clone.ep[0].our_ep=3;clone.ep[0].real_addr=5;clone.ep[0].mps=64;clone.ep[0].attr=3;
 clone_out_configure(2,&clone);assert(clone_out_ready(3));assert(!clone_out_ready(0));
 assert(clone_out_offer(3,data,64,100));data[0]=0;assert(!clone_out_offer(3,data,64,100));
 error=1;clone_out_task(101,send);assert(count==1 && !clone_out_ready(3) && received[0]==0xAB);
 error=0;clone_out_task(102,send);assert(count==2 && clone_out_ready(3));
 assert(clone_out_offer(3,data,0,200));clone_out_task(201,send);assert(count==3 && clone_out_ready(3));
 error=1;clone_out_offer(3,data,64,200);clone_out_task(700,send);assert(clone_out_failed(3) && !clone_out_ready(3));
 clone_out_clear_halt(3);assert(clone_out_ready(3) && !clone_out_failed(3));
 clone_out_task(750,send);assert(count==4); /* The failed OUT packet never replays after CLEAR_FEATURE. */
 error=0;assert(clone_out_offer(3,data,64,751));clone_out_task(752,send);assert(count==5);
 clone_out_reset();assert(!clone_out_ready(3));clone_out_task(800,send);assert(count==5);
 clone_out_configure(2,&clone);assert(!clone_out_offer(3,data,65,900) && clone_out_failed(3));
 puts("PASS: OUT mapping, byte preservation, backpressure, retry, zero packets, timeout, reset and bounds");return 0;
}
