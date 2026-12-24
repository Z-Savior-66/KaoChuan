#include "usb_split.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static usb_split_t bus;
static usb_split_route_t fs={2,2,1},ls={2,1,0};
static uint32_t clock_us;
static uint16_t current_frame;
static unsigned mode,starts,completes,errors,partial,clears,trace_count;
static usb_split_command_t trace[2048];
enum { NORMAL, NYET_ONCE, MDATA_ONCE, STALL, NAK, BUSY, IO_FAIL, DISCONNECT, BAD_TOGGLE, TOO_LONG, DEFER_ONCE, CRC_ONCE, NAK_ONCE };
static uint16_t frame(void){return current_frame;}
static uint32_t now(void){return clock_us;}
static void idle(void){clock_us+=25;current_frame=(uint16_t)((clock_us/125u)&SPLIT_FRAME_MASK);}
static uint8_t issue(const usb_split_command_t *c,uint8_t *data,uint16_t *length)
{
    uint8_t r;assert(trace_count<2048);trace[trace_count++]=*c;*length=0;
    assert(c->microframe==current_frame);assert(c->route.hub==2);
    if(mode==DEFER_ONCE && !errors++){idle();return SPLIT_IO_DEFER;}
    if(!c->complete){
        starts++;if(c->type==3)assert((c->microframe&7u)!=6u);
        return mode==DISCONNECT?SPLIT_DISCONNECT:c->type==3?0:2;
    }
    completes++;
    if(mode==IO_FAIL)return SPLIT_IO_ERROR;
    if(mode==CRC_ONCE && !errors++)return SPLIT_IO_ERROR;
    if(mode==BUSY || (mode==NYET_ONCE && !errors++))return 6;
    if(mode==STALL)return 14;
    if(mode==NAK || (mode==NAK_ONCE && !errors++))return 10;
    if((c->token&15u)!=9)return 2;
    if(mode==TOO_LONG){*length=65;return 3;}
    r=(c->toggle&0x100u)?11:3;
    if(mode==BAD_TOGGLE)r=(c->toggle&0x100u)?3:11;
    if(mode==MDATA_ONCE && !partial++){r=15;*length=3;}else *length=2;
    if(data){data[0]=7;data[1]=9;if(*length>2)data[2]=11;}
    return r;
}
static const usb_split_io_t io={frame,now,issue,idle};
static void reset(unsigned m,uint16_t f)
{
    usb_split_reset(&bus);clock_us=(uint32_t)f*125u;current_frame=f;mode=m;
    starts=completes=errors=partial=clears=trace_count=0;
}
static void advance(void){clock_us+=125;current_frame=(uint16_t)((current_frame+1)&SPLIT_FRAME_MASK);}
static uint8_t take(uint8_t ep,uint16_t *toggle,uint16_t *length)
{
    uint8_t data[64]={0};uint32_t begin=0,end=0;uint8_t r=usb_split_take(&bus,2,ep,0,data,length,toggle,&begin,&end);
    if(!r){assert(end>=begin);assert(data[0]==7 && data[1]==9);}
    return r;
}
static void enqueue(uint8_t ep,uint16_t toggle)
{assert(usb_split_enqueue(&bus,fs,2,ep,0,4,(uint8_t)(ep+1),toggle)==SPLIT_PENDING);}
static void pipeline(unsigned m,uint8_t expected)
{
    uint16_t n=0,t=0;unsigned i;reset(m,0);enqueue(0,0);usb_split_service(&bus,&io,1);
    assert(starts==(m==DEFER_ONCE?0u:1u) && !completes);assert(take(0,&t,&n)==SPLIT_PENDING);
    for(i=0;i<5;i++){advance();usb_split_service(&bus,&io,1);}
    assert(take(0,&t,&n)==expected);
    assert(t==(!expected?0x100:0));assert(!usb_split_pending(&bus,2,0,0));
}
int main(void)
{
    usb_split_command_t c;unsigned i,j;uint8_t data[64],clear,r;uint16_t n,t;uint32_t begin;
    c=usb_split_command(fs,4,0x19,0x100,3,0,5);
    assert(c.split==0x60202u && c.control==(SPLIT_VALID|SPLIT_RX_NO_DATA|SPLIT_RX_NO_RES|0x119));
    c=usb_split_command(ls,4,9,0,3,1,0);assert(c.split==0x68182u && c.control==(SPLIT_VALID|SPLIT_RX_NO_RES|9));
    c=usb_split_command(fs,4,0x0D,0,0,0,0);assert(c.split==0x202 && c.control==(SPLIT_VALID|13));
    c=usb_split_command(fs,4,9,0x100,0,0,0);assert(c.control==(SPLIT_VALID|SPLIT_RX_NO_DATA|0x109));
    c=usb_split_command(fs,4,1,0,0,1,0);assert(c.control==(SPLIT_VALID|SPLIT_TX_NO_DATA|1));
    c=usb_split_command(fs,4,0x21,0,3,0,0);assert(c.control==(SPLIT_VALID|SPLIT_TX_NO_RES|0x21));
    pipeline(NORMAL,0);pipeline(NYET_ONCE,0);pipeline(MDATA_ONCE,0);
    pipeline(STALL,SPLIT_STALL);pipeline(NAK,SPLIT_NAK);pipeline(BUSY,SPLIT_IO_ERROR);
    pipeline(IO_FAIL,SPLIT_IO_ERROR);pipeline(BAD_TOGGLE,SPLIT_TRANSFER_ERROR);
    pipeline(TOO_LONG,SPLIT_TRANSFER_ERROR);pipeline(CRC_ONCE,0);pipeline(DEFER_ONCE,0);
    /* Four ROG interfaces share a TT, while the HS mouse retains one poll/uframe.
     * No blocking idle is called by periodic input scheduling. */
    reset(NORMAL,0);
    for(i=0;i<4;i++)enqueue((uint8_t)i,0);
    for(i=0;i<8;i++){
        begin=clock_us;usb_split_service(&bus,&io,1);assert(clock_us==begin);advance();
    }
    assert(starts==4 && completes==4);
    for(i=0;i<4;i++){t=n=0;assert(take((uint8_t)i,&t,&n)==0 && t==0x100 && n==2);}
    for(i=0;i<trace_count;i++)for(j=i+1;j<trace_count;j++)
        if(!trace[i].complete && !trace[j].complete)assert(trace[i].microframe!=trace[j].microframe);
    /* Don't issue in Y6; late/missed completions must expire, never return stale data. */
    reset(NORMAL,6);enqueue(0,0);usb_split_service(&bus,&io,1);assert(!starts);
    advance();usb_split_service(&bus,&io,1);assert(starts==1);
    for(i=0;i<6;i++)advance();usb_split_service(&bus,&io,1);t=0;
    assert(take(0,&t,&n)==SPLIT_IO_ERROR && !t);
    reset(NORMAL,5);enqueue(0,0);usb_split_service(&bus,&io,1);
    assert(bus.slot[0].limit==3);
    /* Wrap the frame counter, data toggle, capacity and unplug generation. */
    reset(NORMAL,16383);enqueue(0,0x100);usb_split_service(&bus,&io,1);
    advance();advance();usb_split_service(&bus,&io,1);t=0x100;
    assert(take(0,&t,&n)==0 && t==0);
    reset(NORMAL,0);for(i=0;i<SPLIT_SLOTS;i++)enqueue((uint8_t)i,0);
    assert(usb_split_enqueue(&bus,fs,3,0,0,5,1,0)==SPLIT_QUEUE_FULL);
    usb_split_forget(&bus,2);assert(!usb_split_pending(&bus,2,0,0));
    enqueue(0,0);usb_split_service(&bus,&io,1);usb_split_forget(&bus,2);
    advance();advance();usb_split_service(&bus,&io,1);assert(!completes);
    /* Every control SETUP/data/status stage completes its SS/CS pair. Busy NYET
     * never counts as successful OUT, and errors request TT recovery. */
    for(i=0;i<3;i++){
        uint8_t token=i==0?13:i==1?9:1;
        reset(NORMAL,0);clear=1;
        r=usb_split_sync(&bus,&io,fs,4,token,i?0x100:0,0,2000,1,data,&n,&clear);
        assert(r==0 && !clear && starts==1 && completes==1);
        if(i==1)assert(n==2 && data[0]==7);
    }
    reset(NYET_ONCE,0);r=usb_split_sync(&bus,&io,fs,4,13,0,0,2000,1,data,&n,&clear);
    assert(!r && !clear && completes==2 && starts==1);
    reset(NAK_ONCE,0);r=usb_split_sync(&bus,&io,fs,4,9,0,0,2000,1,data,&n,&clear);
    assert(!r && !clear && starts==2);
    reset(BUSY,0);r=usb_split_sync(&bus,&io,fs,4,13,0,0,2000,1,data,&n,&clear);
    assert(r==SPLIT_IO_ERROR && clear && clock_us<=2025);
    reset(IO_FAIL,0);r=usb_split_sync(&bus,&io,fs,4,13,0,0,2000,1,data,&n,&clear);
    assert(r==SPLIT_IO_ERROR && clear && completes==3);
    reset(STALL,0);r=usb_split_sync(&bus,&io,fs,4,9,0,0,2000,1,data,&n,&clear);
    assert(r==SPLIT_STALL && !clear);
    reset(NAK,0);r=usb_split_sync(&bus,&io,fs,4,0x29,0,2,2000,0,data,&n,&clear);
    assert(r==SPLIT_NAK && !clear && starts==1 && completes==1 && clock_us<=150);
    reset(DISCONNECT,0);r=usb_split_sync(&bus,&io,fs,4,9,0,0,2000,1,data,&n,&clear);
    assert(r==SPLIT_DISCONNECT);
    reset(NORMAL,6);r=usb_split_sync(&bus,&io,fs,4,0x21,0,3,2000,1,data,&n,&clear);
    assert(!r && starts==1 && completes==1 && trace[0].microframe==7 && trace[1].microframe==9);
    puts("PASS: SPLIT phases, busy/NAK/STALL/CRC, MDATA, fair nonblocking input, frame wrap, timeout and unplug");
    return 0;
}
