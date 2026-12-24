#include "usb_split.h"
#include <string.h>
enum { FREE, QUEUED, COMPLETE, DONE };
enum { PID_ACK=2, PID_DATA0=3, PID_IN=9, PID_NAK=10, PID_DATA1=11,
       PID_NYET=6, PID_MDATA=15, PID_STALL=14, PID_ERR=12 };
static uint16_t distance(uint16_t a,uint16_t b){return (uint16_t)((a-b)&SPLIT_FRAME_MASK);}
static uint8_t data_pid(uint8_t r){return r==PID_DATA0 || r==PID_DATA1 || r==PID_MDATA;}
static uint8_t matches(uint8_t r,uint16_t toggle){return r==((toggle&0x100u)?PID_DATA1:PID_DATA0);}

usb_split_command_t usb_split_command(usb_split_route_t route,uint8_t address,uint8_t token,
    uint16_t toggle,uint8_t type,uint8_t complete,uint16_t frame)
{
    usb_split_command_t c;
    memset(&c,0,sizeof(c));c.route=route;c.address=address;c.token=token;
    c.toggle=toggle&0x100u;c.type=type;c.complete=complete;c.microframe=frame;
    c.split=(uint32_t)route.hub|((uint32_t)complete<<7)|((uint32_t)route.port<<8)|
        ((uint32_t)(route.speed==0u)<<15)|((uint32_t)type<<17);
    c.control=SPLIT_VALID|token|c.toggle;
    if((token&15u)==PID_IN){
        if(!complete)c.control|=SPLIT_RX_NO_DATA;
        if(complete || type==3u)c.control|=SPLIT_RX_NO_RES;
    }else{
        if(complete)c.control|=SPLIT_TX_NO_DATA;
        else if(type==3u)c.control|=SPLIT_TX_NO_RES;
    }
    return c;
}
void usb_split_reset(usb_split_t *s){memset(s,0,sizeof(*s));}
void usb_split_forget(usb_split_t *s,uint8_t device)
{unsigned i;for(i=0;i<SPLIT_SLOTS;i++)if(s->slot[i].device==device)s->slot[i].state=FREE;}
static usb_split_slot_t *find(usb_split_t *s,uint8_t device,uint8_t iface,uint8_t ep)
{
    unsigned i;
    for(i=0;i<SPLIT_SLOTS;i++)if(s->slot[i].state && s->slot[i].device==device &&
        s->slot[i].iface==iface && s->slot[i].ep==ep)return &s->slot[i];
    return 0;
}
uint8_t usb_split_pending(const usb_split_t *s,uint8_t device,uint8_t iface,uint8_t ep)
{return find((usb_split_t *)s,device,iface,ep)!=0;}
uint8_t usb_split_enqueue(usb_split_t *s,usb_split_route_t route,uint8_t device,uint8_t iface,
    uint8_t ep,uint8_t address,uint8_t number,uint16_t toggle)
{
    unsigned i;usb_split_slot_t *p=find(s,device,iface,ep);if(p)return SPLIT_PENDING;
    for(i=0;i<SPLIT_SLOTS;i++)if(s->slot[i].state==FREE){
        p=&s->slot[i];memset(p,0,sizeof(*p));p->state=QUEUED;p->route=route;
        p->device=device;p->iface=iface;p->ep=ep;p->address=address;p->number=number;
        p->toggle=toggle&0x100u;p->order=++s->order;return SPLIT_PENDING;
    }
    return SPLIT_QUEUE_FULL; /* Capacity pressure is not a device NAK. */
}
static void finish(usb_split_slot_t *p,const usb_split_io_t *io,uint8_t result)
{p->state=DONE;p->result=result;p->ended_us=io->now_us();if(result)p->length=0;}
uint8_t usb_split_take(usb_split_t *s,uint8_t d,uint8_t i,uint8_t e,uint8_t *data,uint16_t *length,
    uint16_t *toggle,uint32_t *begin,uint32_t *end)
{
    usb_split_slot_t *p=find(s,d,i,e);uint8_t r;if(!p || p->state!=DONE)return SPLIT_PENDING;
    r=p->result;*length=p->length;if(!r){memcpy(data,p->data,p->length);*toggle=p->toggle^0x100u;}
    *begin=p->began_us;*end=p->ended_us;p->state=FREE;return r;
}
static uint8_t before(const usb_split_slot_t *a,const usb_split_slot_t *b)
{return !b || (int32_t)(a->order-b->order)<0;}
static void complete_slot(usb_split_slot_t *p,const usb_split_io_t *io,uint16_t frame)
{
    uint8_t r,bytes[SPLIT_PACKET_SIZE];uint16_t n=0;
    usb_split_command_t c=usb_split_command(p->route,p->address,(uint8_t)(PID_IN|(p->number<<4)),p->toggle,3,1,frame);
    do{
        r=io->issue(&c,bytes,&n);
        if(r==SPLIT_IO_DEFER)return;
        if(r==SPLIT_DISCONNECT){finish(p,io,r);return;}
        if(data_pid(r) || r==PID_NYET || r==PID_NAK || r==PID_STALL || r==PID_ERR)break;
        /* USB 2.0 11.18.4(6): retry transport errors in the same microframe. */
    }while(++p->errors<3u && io->frame()==frame);
    p->last_frame=frame;
    if(r==PID_NYET){if(distance(frame,p->start_frame)>=p->limit)finish(p,io,SPLIT_IO_ERROR);return;}
    if(data_pid(r)){
        if(n>SPLIT_PACKET_SIZE-p->length){finish(p,io,SPLIT_TRANSFER_ERROR);return;}
        memcpy(p->data+p->length,bytes,n);p->length=(uint16_t)(p->length+n);
        if(r==PID_MDATA){
            if(distance(frame,p->start_frame)>=p->limit)finish(p,io,SPLIT_TRANSFER_ERROR);
        }else finish(p,io,matches(r,p->toggle)?0:SPLIT_TRANSFER_ERROR);
    }else finish(p,io,r==PID_NAK?SPLIT_NAK:r==PID_STALL?SPLIT_STALL:
        r==PID_ERR?SPLIT_TRANSFER_ERROR:SPLIT_IO_ERROR);
}
void usb_split_service(usb_split_t *s,const usb_split_io_t *io,uint8_t allow_start)
{
    usb_split_slot_t *p;uint16_t frame=io->frame(),age;unsigned i,completed=0;
    /* Oldest first, including MDATA continuations: preserve TT pipeline order. */
    for(;;){
        p=0;
        for(i=0;i<SPLIT_SLOTS;i++)if(s->slot[i].state==COMPLETE){
            usb_split_slot_t *q=&s->slot[i];age=distance(frame,q->start_frame);
            if(age>q->limit){finish(q,io,SPLIT_IO_ERROR);continue;}
            if(age>=2u && q->last_frame!=frame && before(q,p))p=q;
        }
        if(!p)break;
        complete_slot(p,io,frame);
        /* Return to the main loop between batches so a faulty TT cannot consume
         * consecutive HS mouse polling slots with transport-error retries. */
        if(++completed>=2u)break;
        if(io->frame()!=frame)break;
        /* DEFER means a boundary was crossed before the hardware was started. */
        if(p->state==COMPLETE && p->last_frame!=frame)break;
    }
    if(!allow_start)return;
    frame=io->frame();
    /* A single <=64B FS / <=8B LS transaction per TT/microframe is a conservative
     * budget, also valid for a single-TT hub. Y6 starts are forbidden by USB 2.0. */
    if((frame&7u)==6u || (s->start_valid && s->last_start==frame))return;
    p=0;for(i=0;i<SPLIT_SLOTS;i++)if(s->slot[i].state==QUEUED && before(&s->slot[i],p))p=&s->slot[i];
    if(p){
        usb_split_command_t c=usb_split_command(p->route,p->address,(uint8_t)(PID_IN|(p->number<<4)),p->toggle,3,0,frame);
        uint16_t n=0;uint8_t r;
        p->began_us=io->now_us();r=io->issue(&c,0,&n);if(r==SPLIT_IO_DEFER)return;
        s->last_start=frame;s->start_valid=1;
        if(r>=0x10u){finish(p,io,r);return;}
        /* Periodic start-splits are token-only, with no TT ACK. */
        p->state=COMPLETE;p->start_frame=frame;p->last_frame=frame;
        p->limit=(frame&7u)==5u?3u:4u;
    }
}
static uint8_t expired(const usb_split_io_t *io,uint32_t start,uint32_t budget)
{return (uint32_t)(io->now_us()-start)>=budget;}
static void idle(usb_split_t *s,const usb_split_io_t *io)
{usb_split_service(s,io,0);io->idle();}
uint8_t usb_split_sync(usb_split_t *s,const usb_split_io_t *io,usb_split_route_t route,
    uint8_t address,uint8_t token,uint16_t toggle,uint8_t type,uint32_t budget,uint8_t retry_nak,
    uint8_t *data,uint16_t *length,uint8_t *needs_clear)
{
    uint32_t begin=io->now_us();uint16_t frame,start_frame,n;uint8_t r,errors=0,accepted=0;
    usb_split_command_t c;*length=0;*needs_clear=0;
    if(type!=0u && type!=2u && type!=3u)return SPLIT_TRANSFER_ERROR;
restart:
    for(;;){
        if(expired(io,begin,budget))return SPLIT_IO_ERROR;
        frame=io->frame();
        if(type==3u && ((frame&7u)==6u || (s->start_valid && s->last_start==frame))){idle(s,io);continue;}
        c=usb_split_command(route,address,token,toggle,type,0,frame);n=0;r=io->issue(&c,0,&n);
        if(r==SPLIT_IO_DEFER)continue;
        *needs_clear=(uint8_t)(type!=3u);
        if(type==3u){s->last_start=frame;s->start_valid=1;}
        if(r==SPLIT_DISCONNECT)return r;
        if((type==3u && r<0x10u) || (type!=3u && r==PID_ACK)){accepted=1;start_frame=frame;break;}
        if(r==PID_STALL){*needs_clear=0;return SPLIT_STALL;}
        if(r==PID_NAK && !retry_nak){*needs_clear=0;return SPLIT_NAK;}
        if(r!=PID_NAK && ++errors>=3u)return SPLIT_IO_ERROR;
        idle(s,io);
    }
    errors=0;frame=io->frame();
    /* Control/bulk need no periodic two-microframe delay. Bound NYET polling to
     * one attempt per microframe; don't count a busy TT as an endpoint success. */
    for(;;){
        uint16_t age,current=io->frame();
        if(expired(io,begin,budget))break;
        age=distance(current,start_frame);
        if(type==3u && age>((start_frame&7u)==5u?3u:4u))break;
        if((type==3u && age<2u) || current==frame){idle(s,io);continue;}
        frame=current;c=usb_split_command(route,address,token,toggle,type,1,frame);n=0;
retry_complete:
        r=io->issue(&c,data,&n);
        if(r==SPLIT_IO_DEFER){frame=(uint16_t)((frame-1u)&SPLIT_FRAME_MASK);continue;}
        if(r==SPLIT_DISCONNECT)return r;
        if(r==PID_NYET){idle(s,io);continue;}
        if(r==PID_NAK){
            accepted=0;*needs_clear=0;*length=0;errors=0;
            if(!retry_nak)return SPLIT_NAK;
            idle(s,io);goto restart;
        }
        if(r==PID_STALL){*needs_clear=0;return SPLIT_STALL;}
        if((token&15u)!=PID_IN && r==PID_ACK){*needs_clear=0;return 0;}
        if((token&15u)==PID_IN && data_pid(r)){
            /* Synchronous IN is control/bulk (<=64 bytes); periodic HID IN uses
             * the asynchronous MDATA accumulator above. */
            if(r!=PID_MDATA && matches(r,toggle)){*length=n;*needs_clear=0;return 0;}
            break;
        }
        if(r==PID_ERR || ++errors>=3u)break;
        if(io->frame()==frame)goto retry_complete;
    }
    *needs_clear=(uint8_t)(accepted && type!=3u);return SPLIT_IO_ERROR;
}
