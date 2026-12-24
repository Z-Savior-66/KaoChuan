/* EP0 only queues work. The host transfer advances in the main loop.
 * A new SETUP or bus reset invalidates the old result, including a request that
 * was already executing when the device interrupt arrived. */
#include "clone_control.h"
#include "crit.h"
#include <string.h>
static volatile clone_control_phase_t phase;
static uint8_t setup_packet[8],payload[CLONE_CONTROL_MAX],work[CLONE_CONTROL_MAX],owner;
static uint16_t wanted,transfer_length,received,actual,offset,in_flight;
static uint8_t zlp,packet_size=64;
void clone_control_set_packet_size(uint8_t size){packet_size=(size==8||size==16||size==32||size==64)?size:64;}
static uint32_t generation,started,token,failures;
void clone_control_abort(void)
{uint32_t cs=crit_enter();phase=CC_IDLE;token++;crit_exit(cs);}
clone_control_phase_t clone_control_phase(void){return phase;}
uint32_t clone_control_failures(void){return failures;}
uint8_t clone_control_is_current(uint32_t job){return phase==CC_EXEC && job==token;}
uint8_t clone_control_host_busy(uint8_t device){return phase==CC_EXEC && device==owner;}
static void fail(void){phase=CC_ERROR;failures++;}
uint8_t clone_control_begin(uint8_t device,uint32_t gen,const uint8_t setup[8],uint32_t now)
{
 uint32_t cs=crit_enter();token++;memcpy(setup_packet,setup,8);
 owner=device;generation=gen;started=now;received=actual=offset=in_flight=0;zlp=0;
 wanted=(uint16_t)(setup[6]|((uint16_t)setup[7]<<8));
 transfer_length=wanted;
 /* GET_DESCRIPTOR wLength is the host's buffer size. Known descriptors fit in
  * our transfer buffer. Keep the original request length for upstream ZLPs. */
 if (setup[1]==6 && setup[0]==0x80 && setup[3]==3 && wanted>255)
     transfer_length=255;
 else if (wanted>sizeof(payload)) {
     const uint8_t bounded=(setup[1]==6 && ((setup[0]==0x80 && (setup[3]==1 || setup[3]==2 || setup[3]==6 || setup[3]==7 || setup[3]==15)) ||
                           (setup[0]==0x81 && (setup[3]==0x21 || setup[3]==0x22)))) ||
                           ((setup[0]&0xE0u)==0xC0u);
     if (!bounded) {fail();crit_exit(cs);return 0;}
     transfer_length=sizeof(payload);
 }
 setup_packet[6]=(uint8_t)transfer_length;
 setup_packet[7]=(uint8_t)(transfer_length>>8);
 phase=(!(setup[0]&0x80u) && wanted)?CC_OUT:CC_QUEUED;crit_exit(cs);return 1;
}
void clone_control_out(const uint8_t *data,uint16_t length)
{
 if(phase==CC_STATUS_OUT){if(length)fail();else phase=CC_IDLE;return;}
 if(phase!=CC_OUT || length>packet_size || (uint32_t)received+length>wanted){fail();return;}
 if(length)memcpy(payload+received,data,length);received=(uint16_t)(received+length);
 if(received==wanted)phase=CC_QUEUED;
 else if(length<packet_size)fail(); /* A short write is not a successful full SET_REPORT. */
}
uint8_t clone_control_next_in(uint8_t *data,uint16_t *length)
{
 if(phase==CC_STATUS_IN){*length=0;phase=CC_STATUS_IN_FLIGHT;return 1;}
 if(phase!=CC_IN)return 0;
 in_flight=(uint16_t)(actual-offset);if(in_flight>packet_size)in_flight=packet_size;
 if(in_flight)memcpy(data,payload+offset,in_flight);
 *length=in_flight;phase=CC_IN_FLIGHT;return 1;
}
void clone_control_in_done(void)
{
 if(phase==CC_STATUS_IN_FLIGHT){phase=CC_IDLE;return;}
 if(phase!=CC_IN_FLIGHT){fail();return;}
 offset=(uint16_t)(offset+in_flight);
 if(offset<actual)phase=CC_IN;
 else if(zlp && in_flight){zlp=0;phase=CC_IN;}
 else phase=CC_STATUS_OUT;
}
void clone_control_task(uint8_t device,uint32_t gen,uint32_t now,clone_control_request_t request)
{
 uint8_t setup[8],target;uint16_t length;int result;
 uint32_t job,cs=crit_enter();
 if(phase==CC_IDLE || phase==CC_ERROR){crit_exit(cs);return;}
 if(device!=owner || gen!=generation || (uint32_t)(now-started)>2000u){fail();crit_exit(cs);return;}
 if(phase!=CC_QUEUED && phase!=CC_EXEC){crit_exit(cs);return;}
 job=token;target=owner;memcpy(setup,setup_packet,8);length=transfer_length;
 if(phase==CC_QUEUED && !(setup[0]&0x80u) && length)memcpy(work,payload,length);
 phase=CC_EXEC;crit_exit(cs);
 result=request(target,setup,work,&length,job);
 cs=crit_enter();
 if(clone_control_is_current(job) && result!=CC_REQUEST_PENDING){
  if(result || length>transfer_length)fail();
  else if(setup[0]&0x80u){
   actual=length;offset=0;if(length)memcpy(payload,work,length);
   zlp=(uint8_t)(length<wanted && (length%packet_size)==0u);
   phase=wanted?CC_IN:CC_STATUS_IN;
  }else phase=CC_STATUS_IN;
 }
 crit_exit(cs);
}
