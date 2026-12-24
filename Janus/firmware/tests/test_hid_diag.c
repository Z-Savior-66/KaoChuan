#include "hid_diag.h"
#include "state.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint32_t now;
uint32_t runtime_perf_now_us(void){return now;}
uint32_t runtime_perf_clock_hz(void){return 200000000u;}
static uint32_t u32(const uint8_t *p){return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);}
static uint8_t source(uint8_t p,uint8_t d,uint8_t i,uint8_t e,uint16_t o,uint32_t *g,uint8_t *b,uint8_t *n)
{(void)p;(void)i;(void)e;(void)o;if(d!=1)return 1;*g=7;memset(b,0,14);*n=14;return 0;}
int main(void)
{
    uint8_t r[10]={4,1,0,0},b[63];unsigned j;uint32_t epoch;
    state_init();hid_diag_init(source);
    assert(!hid_diag_query(r,9,b));assert(hid_diag_query(r,10,b)==60);
    assert(b[0]==1 && !b[5] && u32(b+8)==7);
    hid_diag_read_result(1,0,0,100,130,1000,0,8);
    hid_diag_read_result(1,0,0,1100,1120,1000,0x2A,0);
    hid_diag_read_result(1,0,0,2600,3600,1000,0xFE,0);
    hid_diag_read_result(1,0,0,4100,4120,1000,0x2E,0);
    hid_diag_query(r,10,b);
    assert(u32(b+12+HD_POLLS*4)==4 && u32(b+12+HD_PACKETS*4)==1);
    assert(u32(b+12+HD_NAK*4)==1 && u32(b+12+HD_NO_RESPONSE*4)==1);
    assert(u32(b+12+HD_READ_MAX_US*4)==1000 && u32(b+12+HD_GAP_MAX_US*4)==1500);
    assert(u32(b+12+HD_LATE*4)==2);
    hid_diag_bind(1,0,0,3);now=0xfffffff0u;
    hid_diag_real_pending(0);now+=40u;hid_diag_output(0,1,0);
    epoch=hid_diag_queue_push(1,3,0);hid_diag_queue_push(1,3,0);hid_diag_queue_push(1,3,1);
    hid_diag_queue_pop(1,3,1234,1,epoch);
    for(j=0;j<5;j++)hid_diag_parse(1,0,0,(uint8_t)j);
    r[0]=5;hid_diag_query(r,10,b);
    assert(u32(b+12+(HD_QUEUE_DEPTH-12)*4)==1 && u32(b+12+(HD_QUEUE_PEAK-12)*4)==2);
    assert(u32(b+12+(HD_QUEUE_DROPS-12)*4)==1 && u32(b+12+(HD_QUEUE_WAIT_MAX_US-12)*4)==1234);
    assert(u32(b+12+(HD_ACCEPTED-12)*4)==1 && u32(b+12+(HD_UNSUPPORTED-12)*4)==1);
    r[6]=6;assert(hid_diag_query(r,10,b)==12 && b[5]==2);r[6]=7;
    assert(hid_diag_query(r,10,b)==60 && !b[5]);r[6]=0;
    r[0]=0;hid_diag_query(r,10,b);assert(u32(b+12+4*4)==40);
    hid_diag_control(1,0,0,9000,0xFE);hid_diag_parse_time(1,0,0,42);r[0]=7;
    assert(hid_diag_query(r,10,b)==36 && u32(b+12)==1 && u32(b+16)==1 && u32(b+20)==9000 && u32(b+28)==42);
    hid_diag_forget(1);r[0]=5;hid_diag_query(r,10,b);assert(u32(b+12+(HD_POLLS)*4)==0);
    hid_diag_bind(1,0,0,3);hid_diag_queue_push(1,3,0);hid_diag_queue_pop(1,3,1234,1,epoch);
    hid_diag_query(r,10,b);assert(u32(b+12+(HD_QUEUE_DEPTH-12)*4)==1);
    r[2]=5;r[3]=0;r[0]=4;
    hid_diag_bind(1,5,0,6);hid_diag_read_result(1,5,0,100,120,1000,0,8);
    assert(hid_diag_query(r,10,b)==60 && !b[5] && u32(b+12+HD_PACKETS*4)==1);
    epoch=hid_diag_queue_push(1,6,0);r[0]=5;hid_diag_query(r,10,b);
    assert(u32(b+12+(HD_QUEUE_DEPTH-12)*4)==1);
    hid_diag_queue_pop(1,6,35,1,epoch);hid_diag_query(r,10,b);
    assert(!u32(b+12+(HD_QUEUE_DEPTH-12)*4) && u32(b+12+(HD_QUEUE_WAIT_MAX_US-12)*4)==35);
    r[0]=4;r[2]=0;hid_diag_query(r,10,b);assert(!u32(b+12+HD_PACKETS*4));
    r[2]=6;assert(hid_diag_query(r,10,b)==12 && b[5]==3);
    r[1]=255;assert(hid_diag_query(r,10,b)==12 && b[5]);
    puts("PASS: sixth-interface diagnostics/queue accounting isolated from the first interface; seventh rejected");
    puts("PASS: endpoint timing/errors, NAK distinction, parse categories, queue accounting, timer wrap, generation checks and bounds");return 0;
}
