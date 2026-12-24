#include "clone_stream.h"
#include "state.h"
#include "crit.h"
#include "hid_diag.h"
#include "runtime_perf.h"
#include <string.h>
#define STREAM_SLOTS 16u
typedef struct { uint16_t length;uint8_t ep,mouse,real_ep;volatile uint8_t pending;uint32_t order,queued_us,diag_epoch;uint8_t data[CLONE_STREAM_PACKET_MAX]; } packet_t;
static packet_t queue[STREAM_SLOTS];
static volatile uint8_t active;
static uint8_t owner=255,mouse_ep,keyboard_ep;
static uint32_t last_buttons,sent_buttons,sequence;
static uint8_t template_data[CLONE_STREAM_PACKET_MAX],keyboard_report[HID_KBD_MAX_REPORT_BYTES],keyboard_valid;
static uint16_t template_len,keyboard_report_len;
static uint32_t owner_generation,dropped;
static clone_ep_map_t endpoints[8];static uint8_t endpoint_count,has_keyboard,keyboard_rid,keyboard_uses_id,keyboard_layout_valid;
static uint8_t mouse_boot_protocol,kbd_boot_protocol;
static hid_kbd_layout_t keyboard_layout;
static hid_mouse_map_t mouse_map;

static void reset_keyboard_idle_baseline(void)
{
    memset(keyboard_report, 0, sizeof(keyboard_report));
    if (kbd_boot_protocol || !keyboard_layout_valid) {
        keyboard_report_len = 8u;
        keyboard_valid = 1u;
    } else {
        keyboard_report_len = hid_kbd_build(&keyboard_layout, 0u, NULL, NULL,
                                            keyboard_report, sizeof(keyboard_report));
        keyboard_valid = (uint8_t)(keyboard_report_len != 0u);
    }
}

void clone_stream_set_boot_protocol(uint8_t is_mouse, uint8_t boot_on)
{
    uint32_t irq = crit_enter();
    uint8_t b = boot_on ? 1u : 0u;
    if (is_mouse) {
        mouse_boot_protocol = b;
    } else if (kbd_boot_protocol != b) {
        kbd_boot_protocol = b;
        reset_keyboard_idle_baseline();
    }
    crit_exit(irq);
}

uint8_t clone_stream_get_boot_protocol(uint8_t is_mouse)
{
    return is_mouse ? mouse_boot_protocol : kbd_boot_protocol;
}

uint8_t clone_stream_has_pending_data(void)
{
    uint8_t i;
    if (!active) return 0u;
    for (i = 0u; i < STREAM_SLOTS; i++) {
        if (queue[i].pending) return 1u;
    }
    return 0u;
}

void clone_stream_flush(void)
{
    uint8_t i;uint32_t irq=crit_enter();
    for(i=0;i<STREAM_SLOTS;i++){if(queue[i].pending)hid_diag_queue_pop(owner,queue[i].real_ep,0,0,queue[i].diag_epoch);queue[i].pending=0;}
    mouse_boot_protocol=0;kbd_boot_protocol=0;
    reset_keyboard_idle_baseline();
    if(template_len)hid_mouse_clear_relative(&mouse_map,template_data,template_len);
    crit_exit(irq);
}
void clone_stream_flush_endpoint(uint8_t ep)
{
    uint32_t irq=crit_enter();
    for(uint8_t i=0;i<STREAM_SLOTS;i++) {
        if(!queue[i].pending || queue[i].ep!=ep)continue;
        hid_diag_queue_pop(owner,queue[i].real_ep,0,0,queue[i].diag_epoch);
        queue[i].pending=0;
    }
    if(ep==keyboard_ep)reset_keyboard_idle_baseline();
    crit_exit(irq);
}
void clone_stream_clear(void)
{
    uint8_t i;uint32_t irq=crit_enter();active=0;
    /* Only pending entries are visible to the consumer. Invalidate 16 flags
     * instead of clearing more than 8KB with every interrupt disabled.
     * offer() overwrites the complete header and advertised payload first. */
    for(i=0;i<STREAM_SLOTS;i++){if(queue[i].pending)hid_diag_queue_pop(owner,queue[i].real_ep,0,0,queue[i].diag_epoch);queue[i].pending=0;}
    sequence=0;template_len=0;keyboard_valid=0;keyboard_report_len=0;keyboard_layout_valid=0;
    mouse_boot_protocol=0;kbd_boot_protocol=0;crit_exit(irq);
}
uint8_t clone_stream_active(void){return active;}
uint32_t clone_stream_drops(void){return dropped;}
void clone_stream_configure(uint8_t device,uint32_t generation,const clone_ctx_t *clone,const hid_mouse_map_t *map)
{
    uint32_t irq;hid_kbd_layout_t keyboard;
    clone_stream_clear();if(!clone || !clone->valid || !map || (clone->has_mouse && !map->valid))return;
    irq=crit_enter();owner=device;owner_generation=generation;mouse_map=*map;
    endpoint_count=clone->ep_count;memcpy(endpoints,clone->ep,sizeof(endpoints));
    mouse_ep=clone_ep_for_usage(clone,CLONE_USAGE_MOUSE);keyboard_ep=clone_ep_for_usage(clone,CLONE_USAGE_KBD);
    has_keyboard=clone->has_kbd;keyboard_uses_id=keyboard_rid=0;keyboard_layout_valid=0;
    mouse_boot_protocol=0;kbd_boot_protocol=0;
    memset(&keyboard_layout,0,sizeof(keyboard_layout));
    if(clone->rpt_kbd_len && hid_parse_kbd_layout(clone->rpt_kbd,clone->rpt_kbd_len,&keyboard) && keyboard.valid){
        keyboard_layout=keyboard;keyboard_layout_valid=1u;
        keyboard_uses_id=keyboard.uses_report_id;keyboard_rid=keyboard.report_id;
    }
    reset_keyboard_idle_baseline();
    last_buttons=sent_buttons=0;
    template_len=clone->has_mouse?hid_mouse_report_len(map):0;
    if(!template_len || template_len>sizeof(template_data) || !hid_mouse_build(map,0,0,0,0,template_data,sizeof(template_data)))template_len=0;
    active=1;crit_exit(irq);
}
uint8_t clone_stream_can_receive(uint8_t device)
{
    uint8_t i;if(!active || device!=owner)return 1;
    for(i=0;i<STREAM_SLOTS;i++)if(!queue[i].pending)return 1;return 0;
}
uint8_t clone_stream_can_receive_endpoint(uint8_t device,uint8_t real_ep)
{
    uint8_t i,j,ep=0,limit=1,count=0,free=0;
    if(!active || device!=owner)return 1;
    for(i=0;i<endpoint_count;i++)if(endpoints[i].is_in && endpoints[i].real_addr==(real_ep|0x80u)){
        ep=endpoints[i].our_ep;limit=endpoints[i].usage==CLONE_USAGE_MOUSE?12u:2u;break;
    }
    if(!ep)return 1;
    for(j=0;j<STREAM_SLOTS;j++) {
        if(!queue[j].pending)free++;
        else if(queue[j].ep==ep)count++;
    }
    return count<limit && free>(ep==mouse_ep ? 0u : 2u);
}
uint8_t clone_stream_offer(uint8_t device,uint32_t generation,uint8_t real_ep,uint8_t keyboard,
                           const uint8_t *data,uint16_t length)
{
    uint8_t i,ep=0,is_mouse=0,slot;uint32_t irq;
    if(!active || device!=owner || generation!=owner_generation || !data)return 0;
    for(i=0;i<endpoint_count;i++)if(endpoints[i].is_in && endpoints[i].real_addr==(uint8_t)(real_ep|0x80u)){
        ep=endpoints[i].our_ep;is_mouse=(uint8_t)(endpoints[i].usage==CLONE_USAGE_MOUSE);break;
    }
    if(!ep)return 0;
    /* Decoded 6KRO/NKRO keyboard reports use the independent keyboard merge/retry path.
     * Non-keyboard Report IDs on that same interface pass keyboard=0 and stream below. */
    if(keyboard)return 0;
    if(g_cfg.pass_mode==PASS_OFF || (keyboard && g_cfg.pass_mode==PASS_MOUSE_ONLY) ||
       (!keyboard && g_cfg.pass_mode==PASS_KBD_ONLY && !is_mouse))return 1;
    irq=crit_enter();
    for(slot=0;slot<STREAM_SLOTS && queue[slot].pending;slot++){}
    if(length>CLONE_STREAM_PACKET_MAX || slot==STREAM_SLOTS){dropped++;hid_diag_queue_push(device,real_ep,1);crit_exit(irq);return 1;}
    queue[slot].length=length;queue[slot].ep=ep;queue[slot].order=sequence++;
    queue[slot].real_ep=real_ep;queue[slot].queued_us=runtime_perf_now_us();queue[slot].diag_epoch=hid_diag_queue_push(device,real_ep,0);
    queue[slot].mouse=(uint8_t)(is_mouse && length>=hid_mouse_report_len(&mouse_map) && (!mouse_map.uses_report_id || (length && data[0]==mouse_map.mouse_report_id)));
    if(length)memcpy(queue[slot].data,data,length);
#if defined(__riscv)
    __asm__ volatile("" ::: "memory");
#endif
    queue[slot].pending=1;crit_exit(irq);return 1;
}
static int32_t field_limit(const hid_field_t *field,int64_t value)
{
    int64_t maximum,minimum;
    if(field->logical_min<0){maximum=field->bit_size==32u?INT32_MAX:((int64_t)1<<(field->bit_size-1u))-1;minimum=-maximum-1;}
    else {minimum=0;maximum=field->bit_size==32u?INT32_MAX:((int64_t)1<<field->bit_size)-1;}
    return (int32_t)(value>maximum?maximum:value<minimum?minimum:value);
}
static void write_field(uint8_t *data,uint16_t length,const hid_field_t *field,uint8_t uses_id,int32_t value,uint8_t max_width)
{
    uint16_t bit;uint8_t i,width=field->bit_size;
    if(!field->found)return;if(width>max_width)width=max_width;
    if((uint32_t)field->bit_offset+(uses_id?8u:0u)+width>(uint32_t)length*8u)return;
    bit=(uint16_t)(field->bit_offset+(uses_id?8u:0u));
    if(!(bit&7u) && !(width&7u)){
        for(i=0;i<width/8u;i++)data[(bit>>3)+i]=(uint8_t)((uint32_t)value>>(8u*i));
        return;
    }
    for(i=0;i<width;i++,bit++){
        uint8_t mask=(uint8_t)(1u<<(bit&7u));
        if((uint32_t)value&((uint32_t)1u<<i))data[bit>>3]|=mask;else data[bit>>3]&=(uint8_t)~mask;
    }
}
/* Return only excess contribution to its original state channel. */
static void return_axis(int32_t excess,int32_t *real,int32_t *injected,int32_t *raw)
{
    int32_t *sources[3]={real,injected,raw};uint8_t i;
    for(i=0;i<3u && excess;i++){
        int32_t take=0;
        if(excess>0 && *sources[i]>0)take=*sources[i]<excess?*sources[i]:excess;
        if(excess<0 && *sources[i]<0)take=*sources[i]>excess?*sources[i]:excess;
        *sources[i]-=take;excess-=take;
    }
}
static void patch_mouse(uint8_t *data,uint16_t length,state_out_t *state,uint8_t raw)
{
    int32_t x=0,y=0,wheel=0,buttons=last_buttons,dx,dy,dw;
    state_out_t credit={0};
    if(raw){
        x=hid_read_field(&mouse_map.x,data,length,mouse_map.uses_report_id);
        y=hid_read_field(&mouse_map.y,data,length,mouse_map.uses_report_id);
        wheel=hid_read_field(&mouse_map.wheel,data,length,mouse_map.uses_report_id);
        buttons=hid_read_field(&mouse_map.buttons,data,length,mouse_map.uses_report_id);
        last_buttons=(uint32_t)buttons;
    }
    if(g_cfg.pass_mode!=PASS_BOTH && g_cfg.pass_mode!=PASS_MOUSE_ONLY){x=y=wheel=buttons=0;}
    if((g_mask.axis_mask&1u)||((g_mask.axis_dir_mask&1u)&&x>0)||((g_mask.axis_dir_mask&2u)&&x<0))x=0;
    if((g_mask.axis_mask&2u)||((g_mask.axis_dir_mask&4u)&&y>0)||((g_mask.axis_dir_mask&8u)&&y<0))y=0;
    if((g_mask.axis_mask&4u)||((g_mask.axis_dir_mask&16u)&&wheel>0)||((g_mask.axis_dir_mask&32u)&&wheel<0))wheel=0;
    dx=field_limit(&mouse_map.x,(int64_t)x+state->dx);
    dy=field_limit(&mouse_map.y,(int64_t)y+state->dy);
    dw=mouse_map.wheel.found?field_limit(&mouse_map.wheel,(int64_t)wheel+state->wheel):0;
    credit=*state;
    return_axis((int32_t)((int64_t)x+state->dx-dx),&state->real_dx,&state->inj_dx,&state->raw_dx);
    return_axis((int32_t)((int64_t)y+state->dy-dy),&state->real_dy,&state->inj_dy,&state->raw_dy);
    {int32_t real=state->real_wheel,inj=state->inj_wheel,raw_wheel=0;
     if(mouse_map.wheel.found)return_axis(wheel+state->wheel-dw,&real,&inj,&raw_wheel);state->real_wheel=(int16_t)real;state->inj_wheel=(int16_t)inj;}
    credit.real_dx-=state->real_dx;credit.real_dy-=state->real_dy;
    credit.inj_dx-=state->inj_dx;credit.inj_dy-=state->inj_dy;
    credit.raw_dx-=state->raw_dx;credit.raw_dy-=state->raw_dy;
    credit.real_wheel-=state->real_wheel;credit.inj_wheel-=state->inj_wheel;
    state_restore_mouse_output(&credit);
    write_field(data,length,&mouse_map.x,mouse_map.uses_report_id,dx,32);
    write_field(data,length,&mouse_map.y,mouse_map.uses_report_id,dy,32);
    write_field(data,length,&mouse_map.wheel,mouse_map.uses_report_id,dw,32);
    buttons=(buttons&~g_mask.btn_mask)|state->btn_mask;
    write_field(data,length,&mouse_map.buttons,mouse_map.uses_report_id,buttons,32);
}
hid_output_result_t clone_stream_tick(const hid_output_io_t *io)
{
    hid_output_result_t result={0};state_out_t state={0};uint8_t data[CLONE_STREAM_PACKET_MAX],ep=mouse_ep,raw=0;
    uint16_t length=0;packet_t *packet=0,*auxiliary=0;uint8_t is_mouse=0;
    if(!active)return result;
    {uint8_t i;
     for(i=0;i<STREAM_SLOTS;i++)if(queue[i].pending && io->ready(io->context,queue[i].ep)){
        packet_t **oldest=queue[i].ep==mouse_ep?&packet:&auxiliary;
        if(!*oldest || (int32_t)(queue[i].order-(*oldest)->order)<0)*oldest=&queue[i];
     }}
    if(packet){ep=packet->ep;length=packet->length;is_mouse=packet->mouse;raw=1;}
    /* Non-owner mice are decoded into g_real instead of the raw clone FIFO.
     * Their movement and button-only changes must also wake the merge path,
     * even when the selected receiver has no input packets of its own. */
    else if(g_real.acc_dx || g_real.acc_dy || g_real.acc_wheel ||
            g_inj.queue_dx || g_inj.queue_dy || g_inj.raw_dx || g_inj.raw_dy || g_inj.acc_wheel ||
            g_inj.seg_head!=g_inj.seg_tail || (uint32_t)((((g_cfg.pass_mode==PASS_BOTH || g_cfg.pass_mode==PASS_MOUSE_ONLY)?(last_buttons|g_real.btn_mask):0)&~g_mask.btn_mask)|g_inj.btn_mask)!=sent_buttons){
        length=template_len;is_mouse=1;
    }
    if((packet || length) && io->ready(io->context,ep)){
        uint8_t boot_ms=(uint8_t)(is_mouse && mouse_boot_protocol);
        uint16_t send_len=length;
        uint32_t cur_btns=sent_buttons;
        if(packet)memcpy(data,packet->data,length);else if(!boot_ms)memcpy(data,template_data,length);
        if(is_mouse){
            if(boot_ms){
                int32_t x=0,y=0,buttons=last_buttons,dx,dy;
                state_out_t credit={0};
                if(raw){
                    x=hid_read_field(&mouse_map.x,data,length,mouse_map.uses_report_id);
                    y=hid_read_field(&mouse_map.y,data,length,mouse_map.uses_report_id);
                    buttons=hid_read_field(&mouse_map.buttons,data,length,mouse_map.uses_report_id);
                    last_buttons=(uint32_t)buttons;
                    memcpy(template_data,data,length);template_len=length;
                }
                if(g_cfg.pass_mode!=PASS_BOTH && g_cfg.pass_mode!=PASS_MOUSE_ONLY){x=y=buttons=0;}
                if((g_mask.axis_mask&1u)||((g_mask.axis_dir_mask&1u)&&x>0)||((g_mask.axis_dir_mask&2u)&&x<0))x=0;
                if((g_mask.axis_mask&2u)||((g_mask.axis_dir_mask&4u)&&y>0)||((g_mask.axis_dir_mask&8u)&&y<0))y=0;
                state_take_output_limited(&state,state_now_ms(),127);
                dx=(int32_t)((int64_t)x+state.dx>127?127:(int64_t)x+state.dx<-127?-127:(int64_t)x+state.dx);
                dy=(int32_t)((int64_t)y+state.dy>127?127:(int64_t)y+state.dy<-127?-127:(int64_t)y+state.dy);
                credit=state;
                return_axis((int32_t)((int64_t)x+state.dx-dx),&state.real_dx,&state.inj_dx,&state.raw_dx);
                return_axis((int32_t)((int64_t)y+state.dy-dy),&state.real_dy,&state.inj_dy,&state.raw_dy);
                credit.real_dx-=state.real_dx;credit.real_dy-=state.real_dy;
                credit.inj_dx-=state.inj_dx;credit.inj_dy-=state.inj_dy;
                credit.raw_dx-=state.raw_dx;credit.raw_dy-=state.raw_dy;
                state_restore_mouse_output(&credit);
                cur_btns=(uint32_t)(((buttons&~g_mask.btn_mask)|state.btn_mask)&7u);
                data[0]=(uint8_t)cur_btns;data[1]=(uint8_t)dx;data[2]=(uint8_t)dy;
                send_len=3u;
            } else {
                if(raw){memcpy(template_data,data,length);template_len=length;}
                else hid_mouse_clear_relative(&mouse_map,data,length);
                state_take_output_limited(&state,state_now_ms(),32767);
                patch_mouse(data,length,&state,raw);
                cur_btns=(uint32_t)hid_read_field(&mouse_map.buttons,data,length,mouse_map.uses_report_id);
            }
        }
        if(io->send(io->context,ep,data,send_len)){
            if(is_mouse)sent_buttons=cur_btns;
            if(packet){hid_diag_queue_pop(owner,packet->real_ep,runtime_perf_now_us()-packet->queued_us,1,packet->diag_epoch);packet->pending=0;}
            if(is_mouse){uint8_t more=0,i;for(i=0;i<STREAM_SLOTS;i++)if(queue[i].pending && queue[i].mouse){more=1;break;}
                hid_diag_output(0,1,(uint8_t)(more || g_real.acc_dx || g_real.acc_dy || g_real.acc_wheel));}
            result.mouse_sent=1;result.real_move=(uint8_t)(is_mouse && (raw || state.real_dx || state.real_dy || state.real_wheel));
            result.injected_move=(uint8_t)(state.inj_dx||state.inj_dy||state.raw_dx||state.raw_dy||state.inj_wheel);
        } else if(is_mouse){state_restore_mouse_output(&state);hid_diag_output(0,2,1);}
    }
    else if(packet || length)hid_diag_output(0,0,1);
    /* Independent USB endpoints have independent polling opportunities.
     * A vendor/consumer packet must not occupy the mouse's only opportunity
     * and indefinitely postpone injection. Bound ISR work to one mouse and
     * one auxiliary packet, keeping FIFO order within each endpoint. */
    if(auxiliary && io->ready(io->context,auxiliary->ep) &&
       io->send(io->context,auxiliary->ep,auxiliary->data,auxiliary->length)){
        hid_diag_queue_pop(owner,auxiliary->real_ep,runtime_perf_now_us()-auxiliary->queued_us,1,auxiliary->diag_epoch);
        auxiliary->pending=0;result.mouse_sent=1;
    }
    if(has_keyboard && keyboard_ep && io->ready(io->context,keyboard_ep)){
        uint8_t bytes[HID_KBD_MAX_REPORT_BYTES]={0};
        uint16_t klen=0u;
        state_peek_keyboard(&state);
        if(kbd_boot_protocol || !keyboard_layout_valid){
            bytes[0]=state.kbd_mod;
            memcpy(bytes+2u,state.kbd_keys,6u);
            klen=8u;
        } else {
            klen=hid_kbd_build(&keyboard_layout,state.kbd_mod,state.kbd_keys,state.kbd_bitmap,bytes,sizeof(bytes));
        }
        if(klen && (!keyboard_valid || klen!=keyboard_report_len || memcmp(bytes,keyboard_report,klen)) &&
           io->send(io->context,keyboard_ep,bytes,klen)){
            memcpy(keyboard_report,bytes,klen);keyboard_report_len=klen;keyboard_valid=1;result.keyboard_sent=1;
            hid_diag_output(1,1,0);
        }
        else if(keyboard_valid && klen==keyboard_report_len && !memcmp(bytes,keyboard_report,klen))hid_diag_output(1,1,0);
    }
    return result;
}
