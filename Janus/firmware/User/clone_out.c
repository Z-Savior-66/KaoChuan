/* One bounded slot per OUT endpoint. RX stays NAK until the real device accepts
 * the packet, so later host writes cannot overwrite an outstanding request. */
#include "clone_out.h"
#include "crit.h"
#include <string.h>
typedef struct { uint8_t real_ep,enabled;volatile uint8_t pending,failed;uint16_t length,mps;
                 uint32_t since;uint8_t data[512]; } slot_t;
static slot_t slots[7];static uint8_t owner,cursor;
static uint32_t epoch;
void clone_out_reset(void){uint32_t cs=crit_enter();epoch++;memset(slots,0,sizeof(slots));cursor=0;crit_exit(cs);}
void clone_out_configure(uint8_t device,const clone_ctx_t *clone)
{
 uint8_t i;clone_out_reset();owner=device;if(!clone)return;
 for(i=0;i<clone->ep_count;i++){
  const clone_ep_map_t *ep=&clone->ep[i];slot_t*s;
  if(ep->is_in || !ep->our_ep || ep->our_ep>7u || (ep->attr!=2 && ep->attr!=3))continue;
  s=&slots[ep->our_ep-1];s->real_ep=(uint8_t)(ep->real_addr&15u);s->mps=ep->mps;s->enabled=1;
 }
}
uint8_t clone_out_ready(uint8_t ep)
{return ep && ep<=7u && slots[ep-1].enabled && !slots[ep-1].pending && !slots[ep-1].failed;}
uint8_t clone_out_failed(uint8_t ep){return ep && ep<=7u && slots[ep-1].failed;}
void clone_out_clear_halt(uint8_t ep)
{
 if(!ep || ep>7u)return;
 uint32_t cs=crit_enter();
 slots[ep-1].pending=slots[ep-1].failed=0;
 crit_exit(cs);
}
uint8_t clone_out_offer(uint8_t ep,const uint8_t *data,uint16_t length,uint32_t now)
{
 slot_t*s;if(!clone_out_ready(ep))return 0;s=&slots[ep-1];
 if(length>sizeof(s->data) || length>s->mps){s->failed=1;return 0;}
 if(length)memcpy(s->data,data,length);s->length=length;s->since=now;s->pending=1;return 1;
}
void clone_out_task(uint32_t now,clone_out_send_t send)
{
 uint8_t i;for(i=0;i<7;i++){
  uint8_t index=cursor++;slot_t*s;if(cursor==7)cursor=0;s=&slots[index];
  if(!s->pending || s->failed)continue;
  {uint8_t data[512],result,target,ep;uint16_t length;uint32_t job,cs=crit_enter();
   job=epoch;length=s->length;target=owner;ep=s->real_ep;if(length)memcpy(data,s->data,length);crit_exit(cs);
   result=send(target,ep,data,length);cs=crit_enter();
   if(epoch==job){if(!result)s->pending=0;else if((uint32_t)(now-s->since)>=500u)s->failed=1;}
   crit_exit(cs);}
  break; /* at most one host transaction per main-loop turn */
 }
}
