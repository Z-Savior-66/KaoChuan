#include "hid_diag.h"
#include "runtime_perf.h"
#include "irq_guard.h"
#include "state.h"
#include <string.h>
#define HID_DIAG_POOL_SLOTS 32u
typedef struct { uint32_t word[HID_DIAG_WORDS],detail[6],last_us;uint8_t valid; } endpoint_diag_t;
static endpoint_diag_t endpoint_pool[HID_DIAG_POOL_SLOTS];
static uint8_t endpoint_slot[HID_DIAG_DEVICES][HID_DIAG_INTERFACES][HID_DIAG_ENDPOINTS];
static uint8_t endpoint_used[HID_DIAG_POOL_SLOTS];
_Static_assert(HID_DIAG_INTERFACES*HID_DIAG_ENDPOINTS<256u,"Endpoint diagnostic selector must fit in one byte");
static uint8_t endpoint_index[HID_DIAG_DEVICES][16];
static uint32_t queue_epoch[HID_DIAG_DEVICES];
/* mouse sent, busy, send failed, pending displacement peak, mouse/key age,
 * clone depth/peak/drops, host loop maximum. */
static uint32_t global[10],pending_since[2];
static uint8_t pending[2];
static hid_diag_source_reader_t source_reader;
static uint8_t valid_coords(uint8_t d,uint8_t i,uint8_t e)
{return d<HID_DIAG_DEVICES && i<HID_DIAG_INTERFACES && e<HID_DIAG_ENDPOINTS;}
static endpoint_diag_t *peek(uint8_t d,uint8_t i,uint8_t e)
{
    uint8_t slot;
    if(!valid_coords(d,i,e))return 0;
    slot=endpoint_slot[d][i][e];
    return (slot && slot<=HID_DIAG_POOL_SLOTS)?&endpoint_pool[slot-1u]:0;
}
static endpoint_diag_t *get(uint8_t d,uint8_t i,uint8_t e)
{
    uint8_t slot,s;uint32_t irq;
    if(!valid_coords(d,i,e))return 0;
    slot=endpoint_slot[d][i][e];
    if(slot && slot<=HID_DIAG_POOL_SLOTS)return &endpoint_pool[slot-1u];
    irq=irq_guard_enter();
    slot=endpoint_slot[d][i][e];
    if(!slot){
        for(s=0;s<HID_DIAG_POOL_SLOTS;s++)if(!endpoint_used[s]){
            endpoint_used[s]=1u;
            memset(&endpoint_pool[s],0,sizeof(endpoint_pool[s]));
            slot=(uint8_t)(s+1u);
            endpoint_slot[d][i][e]=slot;
            break;
        }
    }
    irq_guard_leave(irq);
    return (slot && slot<=HID_DIAG_POOL_SLOTS)?&endpoint_pool[slot-1u]:0;
}
static endpoint_diag_t *by_address(uint8_t d,uint8_t a)
{
    uint8_t index;if(d>=HID_DIAG_DEVICES || !(a&15u))return 0;
    index=endpoint_index[d][a&15u];return index?peek(d,(uint8_t)((index-1u)/4u),(uint8_t)((index-1u)%4u)):0;
}
static void maximum(uint32_t *value,uint32_t sample){if(sample>*value)*value=sample;}
static void put32(uint8_t *p,uint32_t v){p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8);p[2]=(uint8_t)(v>>16);p[3]=(uint8_t)(v>>24);}
static uint32_t read32(const uint8_t *p){return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);}
void hid_diag_init(hid_diag_source_reader_t reader)
{
    /* Called once before Host enumeration. No ISR consumes this storage yet. */
    memset(endpoint_pool,0,sizeof(endpoint_pool));
    memset(endpoint_slot,0,sizeof(endpoint_slot));
    memset(endpoint_used,0,sizeof(endpoint_used));
    memset(endpoint_index,0,sizeof(endpoint_index));
    memset(global,0,sizeof(global));memset(pending,0,sizeof(pending));source_reader=reader;
    memset(queue_epoch,0,sizeof(queue_epoch));
}
void hid_diag_forget(uint8_t device)
{
    uint8_t i,e;if(device>=HID_DIAG_DEVICES)return;
    {uint32_t irq=irq_guard_enter();queue_epoch[device]++;irq_guard_leave(irq);}
    /* Main-loop storage: ISR touches queues only. Invalidate old queue accounting
     * before resetting each small entry; do not mask IRQs across the whole table. */
    for(i=0;i<HID_DIAG_INTERFACES;i++)for(e=0;e<HID_DIAG_ENDPOINTS;e++){
        uint8_t slot=endpoint_slot[device][i][e];
        if(slot && slot<=HID_DIAG_POOL_SLOTS){
            endpoint_diag_t *p=&endpoint_pool[slot-1u];uint32_t irq=irq_guard_enter();
            if(global[6]>=p->word[HD_QUEUE_DEPTH])global[6]-=p->word[HD_QUEUE_DEPTH];
            endpoint_slot[device][i][e]=0u;endpoint_used[slot-1u]=0u;
            memset(p,0,sizeof(*p));irq_guard_leave(irq);
        }
    }
    memset(endpoint_index[device],0,sizeof(endpoint_index[device]));
}
void hid_diag_bind(uint8_t d,uint8_t i,uint8_t e,uint8_t a)
{if(get(d,i,e) && (a&15u))endpoint_index[d][a&15u]=(uint8_t)(i*4u+e+1u);}
void hid_diag_read_result(uint8_t d,uint8_t i,uint8_t e,uint32_t begin,uint32_t end,
    uint32_t period,uint8_t result,uint16_t length)
{
    endpoint_diag_t *p=get(d,i,e);uint32_t elapsed=end-begin,gap;if(!p)return;
    p->word[HD_POLLS]++;p->word[HD_READ_TOTAL_US]+=elapsed;maximum(&p->word[HD_READ_MAX_US],elapsed);
    if(elapsed>250u)p->word[HD_SLOW_READS]++;
    if(p->valid){gap=begin-p->last_us;maximum(&p->word[HD_GAP_MAX_US],gap);p->word[HD_GAP_TOTAL_US]+=gap;
        if(period && gap>period+250u)p->word[HD_LATE]++;}
    p->valid=1;p->last_us=begin;
    /* WCH errors: transfer=0x20, NAK=0xA, STALL=0xE, no response=0xFE.
     * NO_RESPONSE is the vendor's generic transaction timeout, not a guessed NAK. */
    if(result==0){p->word[HD_PACKETS]++;p->word[HD_BYTES]+=length;}
    else if(result==0x2Au)p->word[HD_NAK]++;
    else if(result==0x2Eu)p->word[HD_STALL]++;
    else if(result==0xFEu)p->word[HD_NO_RESPONSE]++;
    else p->word[HD_OTHER_ERRORS]++;
}
void hid_diag_parse(uint8_t d,uint8_t i,uint8_t e,uint8_t result)
{
    static const uint8_t index[]={HD_ACCEPTED,HD_SHORT,HD_OTHER_ID,HD_UNSUPPORTED,HD_PARSE_ERROR};
    endpoint_diag_t *p=get(d,i,e);if(p && result<sizeof(index))p->word[index[result]]++;
}
void hid_diag_backpressure(uint8_t d,uint8_t i,uint8_t e)
{endpoint_diag_t *p=get(d,i,e);if(p)p->word[HD_BACKPRESSURE]++;}
void hid_diag_control(uint8_t d,uint8_t i,uint8_t e,uint32_t elapsed,uint8_t result)
{endpoint_diag_t *p=get(d,i,e);if(!p)return;p->detail[0]++;p->detail[1]+=result!=0;maximum(&p->detail[2],elapsed);p->detail[3]+=elapsed;}
void hid_diag_parse_time(uint8_t d,uint8_t i,uint8_t e,uint32_t elapsed)
{endpoint_diag_t *p=get(d,i,e);if(!p)return;maximum(&p->detail[4],elapsed);p->detail[5]+=elapsed;}
uint32_t hid_diag_queue_push(uint8_t d,uint8_t a,uint8_t dropped)
{
    endpoint_diag_t *p=by_address(d,a);uint32_t irq,epoch;if(!p)return 0;irq=irq_guard_enter();epoch=queue_epoch[d];
    if(dropped){p->word[HD_QUEUE_DROPS]++;global[8]++;}
    else {p->word[HD_QUEUE_DEPTH]++;maximum(&p->word[HD_QUEUE_PEAK],p->word[HD_QUEUE_DEPTH]);
        global[6]++;maximum(&global[7],global[6]);}
    irq_guard_leave(irq);return epoch;
}
void hid_diag_queue_pop(uint8_t d,uint8_t a,uint32_t wait,uint8_t delivered,uint32_t epoch)
{
    endpoint_diag_t *p=by_address(d,a);uint32_t irq;if(!p)return;irq=irq_guard_enter();
    if(epoch!=queue_epoch[d]){irq_guard_leave(irq);return;}
    if(p->word[HD_QUEUE_DEPTH]){p->word[HD_QUEUE_DEPTH]--;if(global[6])global[6]--;}
    if(delivered){maximum(&p->word[HD_QUEUE_WAIT_MAX_US],wait);p->word[HD_QUEUE_WAIT_TOTAL_US]+=wait;}
    irq_guard_leave(irq);
}
void hid_diag_real_pending(uint8_t keyboard)
{
    uint32_t now=runtime_perf_now_us(),irq;keyboard=keyboard?1u:0u;irq=irq_guard_enter();
    if(!pending[keyboard]){pending_since[keyboard]=now;pending[keyboard]=1;}
    if(!keyboard){int64_t x=g_real.acc_dx,y=g_real.acc_dy;
        maximum(&global[3],(uint32_t)((x<0?-x:x)>(y<0?-y:y)?(x<0?-x:x):(y<0?-y:y)));}
    irq_guard_leave(irq);
}
void hid_diag_output(uint8_t keyboard,uint8_t outcome,uint8_t remaining)
{
    uint32_t now,irq,age;keyboard=keyboard?1u:0u;
    if(!keyboard){if(outcome==1u)global[0]++;else if(outcome==0u)global[1]++;else global[2]++;}
    if(!pending[keyboard])return;
    now=runtime_perf_now_us();irq=irq_guard_enter();age=now-pending_since[keyboard];
    maximum(&global[keyboard?5:4],age);
    if(outcome==1u && !remaining)pending[keyboard]=0;
    irq_guard_leave(irq);
}
void hid_diag_host_loop(uint32_t elapsed){maximum(&global[9],elapsed);}
uint8_t hid_diag_query(const uint8_t *r,uint8_t length,uint8_t out[63])
{
    uint8_t n=0,status=0,j;uint32_t generation=0,irq,copy[12];endpoint_diag_t *p;
    if(length!=10u)return 0;
    memset(out,0,63);out[0]=1;memcpy(out+1,r,4);out[6]=r[4];out[7]=r[5];
    if(r[0]==0u){
        uint32_t age=runtime_perf_now_us();int64_t x,y;
        irq=irq_guard_enter();x=g_real.acc_dx;y=g_real.acc_dy;
        uint32_t amount=(uint32_t)((x<0?-x:x)>(y<0?-y:y)?(x<0?-x:x):(y<0?-y:y));
        maximum(&global[3],amount);
        for(j=0;j<2;j++)if(pending[j])maximum(&global[j?5:4],age-pending_since[j]);
        memcpy(copy,global,sizeof(global));irq_guard_leave(irq);
        copy[10]=state_now_ms();copy[11]=runtime_perf_clock_hz();
        for(j=0;j<12;j++){put32(out+12u+4u*j,copy[j]);}
        n=48;
    }else if(r[0]==4u || r[0]==5u || r[0]==7u){
        uint8_t metadata[51],metadata_len=0;
        status=source_reader?source_reader(6,r[1],r[2],r[3],0,&generation,metadata,&metadata_len):1u;
        if(!valid_coords(r[1],r[2],r[3]))status=3;
        if(!status){
            uint8_t count=r[0]==7u?6u:12u;
            p=peek(r[1],r[2],r[3]);
            if(p){irq=irq_guard_enter();memcpy(copy,r[0]==7u?p->detail:p->word+(r[0]==5u?12u:0u),count*4u);irq_guard_leave(irq);}
            else memset(copy,0,count*4u);
            for(j=0;j<count;j++){put32(out+12u+4u*j,copy[j]);}
            n=(uint8_t)(count*4u);}
    }else if(source_reader){status=source_reader(r[0],r[1],r[2],r[3],(uint16_t)(r[4]|((uint16_t)r[5]<<8)),&generation,out+12,&n);}
    else status=1;
    if(n>51u){status=3;n=0;}
    if(r[0] && read32(r+6) && read32(r+6)!=generation){status=2;n=0;}
    if(status){n=0;}
    out[5]=status;put32(out+8,generation);return (uint8_t)(12u+n);
}
