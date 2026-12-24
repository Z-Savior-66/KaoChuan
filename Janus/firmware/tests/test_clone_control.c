#include "clone_control.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint8_t error,abort_inside,write_data[512];
static uint16_t response_length;static unsigned requests;
static unsigned pending_steps;
static int request(uint8_t device,const uint8_t setup[8],uint8_t *data,uint16_t *length,uint32_t job)
{
 unsigned i;assert(device==2);requests++;
 assert(clone_control_is_current(job));
 if(pending_steps){pending_steps--;return CC_REQUEST_PENDING;}
 if(abort_inside)clone_control_abort();
 if(setup[0]&0x80u){assert(*length>=response_length);*length=response_length;for(i=0;i<*length;i++)data[i]=(uint8_t)i;}
 else memcpy(write_data,data,*length);
 return error;
}
static void begin(uint8_t direction,uint16_t length)
{uint8_t setup[8]={direction,1,0,3,2,0,(uint8_t)length,(uint8_t)(length>>8)};clone_control_begin(2,99,setup,100);}
int main(void)
{
 uint8_t data[64];uint16_t n;unsigned i;
 begin(0xA1,200);assert(!requests && clone_control_phase()==CC_QUEUED);
 response_length=130;clone_control_task(2,99,101,request);assert(requests==1);
 for(i=0;i<3;i++){
  assert(clone_control_next_in(data,&n));assert(n==(i<2?64:2));
  assert(data[0]==(uint8_t)(i*64));assert(!clone_control_next_in(data,&n));clone_control_in_done();
 }
 assert(clone_control_phase()==CC_STATUS_OUT);clone_control_out(data,0);assert(clone_control_phase()==CC_IDLE);
 begin(0xA1,200);response_length=128;clone_control_task(2,99,101,request);
 for(i=0;i<3;i++){assert(clone_control_next_in(data,&n));assert(n==(i<2?64:0));clone_control_in_done();}
 assert(clone_control_phase()==CC_STATUS_OUT);
 begin(0xA1,64);response_length=64;clone_control_task(2,99,101,request);
 assert(clone_control_next_in(data,&n)&&n==64);clone_control_in_done();assert(clone_control_phase()==CC_STATUS_OUT);
 puts("PASS: multi-packet reads, short reads, exact-length and terminating zero packets");
 begin(0x21,130);for(i=0;i<3;i++){
  memset(data,(int)i,64);clone_control_out(data,(uint16_t)(i<2?64:2));
  assert(clone_control_phase()==(i<2?CC_OUT:CC_QUEUED));
 }
 assert(!clone_control_next_in(data,&n));clone_control_task(2,99,101,request);
 assert(write_data[0]==0&&write_data[64]==1&&write_data[129]==2);
 assert(clone_control_next_in(data,&n)&&n==0);clone_control_in_done();assert(clone_control_phase()==CC_IDLE);
 begin(0x21,130);clone_control_out(data,2);assert(clone_control_phase()==CC_ERROR);
 puts("PASS: writes wait for all OUT bytes and real-device success before status ACK");
 begin(0xA1,10);clone_control_task(2,100,101,request);assert(clone_control_phase()==CC_ERROR);
 begin(0xA1,10);clone_control_task(255,0,101,request);assert(clone_control_phase()==CC_ERROR);
 begin(0xA1,10);clone_control_task(2,99,2101,request);assert(clone_control_phase()==CC_ERROR);
 begin(0xA1,10);error=1;response_length=0;clone_control_task(2,99,101,request);assert(clone_control_phase()==CC_ERROR);
 error=0;abort_inside=1;begin(0xA1,10);clone_control_task(2,99,101,request);assert(clone_control_phase()==CC_IDLE);
 abort_inside=0;begin(0xA1,10);clone_control_abort();assert(!clone_control_next_in(data,&n));
 clone_control_set_packet_size(8);begin(0xA1,25);response_length=16;
 clone_control_task(2,99,101,request);
 for(i=0;i<3;i++){assert(clone_control_next_in(data,&n));assert(n==(i<2?8:0));clone_control_in_done();}
 assert(clone_control_phase()==CC_STATUS_OUT);
 clone_control_set_packet_size(64);begin(0x21,0);response_length=0;
 clone_control_task(2,99,101,request);assert(clone_control_next_in(data,&n)&&n==0);
 clone_control_in_done();assert(clone_control_phase()==CC_IDLE);
 begin(0xA1,513);assert(clone_control_phase()==CC_ERROR);
 pending_steps=2;begin(0xA1,16);response_length=16;
 clone_control_task(2,99,101,request);assert(clone_control_host_busy(2) && !clone_control_host_busy(3));
 clone_control_task(2,99,102,request);assert(!clone_control_next_in(data,&n));
 clone_control_task(2,99,103,request);assert(!clone_control_host_busy(2) && clone_control_next_in(data,&n) && n==16);
 pending_steps=1;begin(0xA1,16);clone_control_task(2,99,101,request);
 clone_control_task(2,99,2101,request);assert(!clone_control_host_busy(2) && clone_control_phase()==CC_ERROR);
 puts("PASS: replacement, disconnect, timeout, device errors, reset and stale completion rejection");
 return 0;
}
