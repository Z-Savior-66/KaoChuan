/* Captured descriptors + generated test reports; no claim of hardware replay. */
#include "clone_source.h"
#include "clone_stream.h"
#include "state.h"
#include "customer_rog_output_fixture.h"
#include <stdio.h>
#include <string.h>

static unsigned failures,sends;
static uint8_t blocked,fail_send,packet[512];
static uint16_t packet_len;
#define CHECK(x) do{if(!(x)){printf("FAIL %u: %s\n",__LINE__,#x);failures++;}}while(0)
static int ready(void *context,uint8_t ep){(void)context;(void)ep;return !blocked;}
static int send(void *context,uint8_t ep,const uint8_t *data,uint16_t length)
{(void)context;(void)ep;if(fail_send)return 0;memcpy(packet,data,length);packet_len=length;sends++;return 1;}
static const hid_output_io_t io={0,ready,send};
static void report(uint8_t device,uint8_t iface,const uint8_t *data,uint16_t length)
{
    hid_kbd_layout_t k;hid_mouse_map_t m;uint8_t kind=0;
    if(hid_parse_kbd_layout(data,length,&k) && k.boot_compatible)kind=2;
    else if(hid_parse_mouse_map(data,length,&m))kind=1;
    clone_source_report(device,iface,kind,data,length);
}
static void load(uint8_t keyboard,uint8_t mouse)
{
    const uint8_t dev[18]={18,1,0,2,0,0,0,64};
    clone_source_reset();
    clone_source_begin(keyboard,1);clone_set_device_desc(&clone_source_edit(keyboard)->data,dev,sizeof(dev));
    clone_source_config(keyboard,customer_output_d1_config,sizeof(customer_output_d1_config));
    report(keyboard,0,customer_output_d1_report0,sizeof(customer_output_d1_report0));
    report(keyboard,1,customer_output_d1_report1,sizeof(customer_output_d1_report1));
    report(keyboard,2,customer_output_d1_report2,sizeof(customer_output_d1_report2));
    clone_source_finish(keyboard,1);
    clone_source_begin(mouse,1);clone_set_device_desc(&clone_source_edit(mouse)->data,dev,sizeof(dev));
    clone_source_config(mouse,customer_output_d2_config,sizeof(customer_output_d2_config));
    report(mouse,0,customer_output_d2_report0,sizeof(customer_output_d2_report0));
    report(mouse,1,customer_output_d2_report1,sizeof(customer_output_d2_report1));
    report(mouse,2,customer_output_d2_report2,sizeof(customer_output_d2_report2));
    report(mouse,3,customer_output_d2_report3,sizeof(customer_output_d2_report3));
    clone_source_finish(mouse,1);
}
static int32_t field(const hid_field_t *f,const hid_mouse_map_t *map)
{return hid_read_field(f,packet,packet_len,map->uses_report_id);}
int main(void)
{
    uint8_t id=255;clone_ctx_t clone;clone_emit_plan_t plan;unsigned before;
    load(1,2);clone_source_selected(&id);CHECK(id==2);
    load(2,1);clone_source_selected(&id);CHECK(id==1);
    puts("CHECKED: dedicated ROG mouse interface outranks keyboard's embedded mouse for either port order");

    /* Even when an existing keyboard identity remains selected, its idle
     * receiver must not suppress real movement from the other mouse. */
    load(1,2);clone=clone_source_edit(1)->data;
    CHECK(clone_finalize(&clone,1,255));CHECK(clone_plan_emit(&clone,&plan));CHECK(plan.map_valid);
    state_init();clone_stream_configure(1,clone_source_edit(1)->generation,&clone,&plan.mouse_map);
    clone_stream_tick(&io);before=sends;
    state_real_add_move(37,-19,1);state_real_set_buttons(1);
    clone_stream_tick(&io);
    CHECK(sends==before+1 && field(&plan.mouse_map.x,&plan.mouse_map)==37 && field(&plan.mouse_map.y,&plan.mouse_map)==-19);
    CHECK(field(&plan.mouse_map.wheel,&plan.mouse_map)==1 && (field(&plan.mouse_map.buttons,&plan.mouse_map)&1));
    CHECK(!g_real.acc_dx && !g_real.acc_dy && !g_real.acc_wheel);
    before=sends;clone_stream_tick(&io);CHECK(sends==before);
    state_real_set_buttons(0);clone_stream_tick(&io);CHECK(sends==before+1 && !field(&plan.mouse_map.buttons,&plan.mouse_map));
    before=sends;state_real_set_buttons(2);clone_stream_tick(&io);CHECK(sends==before+1 && field(&plan.mouse_map.buttons,&plan.mouse_map)==2);
    state_real_set_buttons(0);clone_stream_tick(&io);
    before=sends;state_real_add_move(7,0,0);blocked=1;clone_stream_tick(&io);
    CHECK(sends==before && g_real.acc_dx==7);blocked=0;fail_send=1;clone_stream_tick(&io);CHECK(g_real.acc_dx==7);
    fail_send=0;clone_stream_tick(&io);CHECK(sends==before+1 && !g_real.acc_dx && field(&plan.mouse_map.x,&plan.mouse_map)==7);
    state_mask_set_axis(0,1);state_mask_set_button(1,1);state_real_add_move(20,0,0);state_real_set_buttons(1);
    clone_stream_tick(&io);CHECK(!g_real.acc_dx && !field(&plan.mouse_map.x,&plan.mouse_map) && !field(&plan.mouse_map.buttons,&plan.mouse_map));
    state_real_add_move(20,0,0);state_inj_add_move(3,0);clone_stream_tick(&io);
    CHECK(field(&plan.mouse_map.x,&plan.mouse_map)==3 && !g_real.acc_dx && !g_inj.queue_dx);
    clone_stream_clear();
    /* Generated 11-byte reports matching the captured ROG descriptor; exercise
     * the selected physical mouse and a second real mouse without duplication. */
    clone=clone_source_edit(2)->data;
    CHECK(clone_finalize(&clone,1,255));CHECK(clone_plan_emit(&clone,&plan));
    CHECK(plan.map_valid && hid_mouse_report_len(&plan.mouse_map)==11);
    state_init();clone_stream_configure(2,clone_source_edit(2)->generation,&clone,&plan.mouse_map);
    {
        uint8_t generated[11];hid_output_result_t result;
        CHECK(hid_mouse_build(&plan.mouse_map,12,-7,1,3,generated,sizeof(generated)));
        state_real_set_buttons(3);CHECK(clone_stream_offer(2,clone_source_edit(2)->generation,2,0,generated,sizeof(generated)));
        result=clone_stream_tick(&io);
        CHECK(result.mouse_sent && result.real_move && field(&plan.mouse_map.x,&plan.mouse_map)==12 && field(&plan.mouse_map.y,&plan.mouse_map)==-7);
        CHECK(field(&plan.mouse_map.wheel,&plan.mouse_map)==1 && field(&plan.mouse_map.buttons,&plan.mouse_map)==3);
        CHECK(!g_real.acc_dx && !g_real.acc_dy);before=sends;clone_stream_tick(&io);CHECK(sends==before);
        CHECK(hid_mouse_build(&plan.mouse_map,32760,0,0,3,generated,sizeof(generated)));
        CHECK(clone_stream_offer(2,clone_source_edit(2)->generation,2,0,generated,sizeof(generated)));
        state_real_add_move(100,0,0);clone_stream_tick(&io);
        CHECK(field(&plan.mouse_map.x,&plan.mouse_map)==32767 && g_real.acc_dx==93);
        clone_stream_tick(&io);CHECK(field(&plan.mouse_map.x,&plan.mouse_map)==93 && !g_real.acc_dx);
    }
    clone_stream_clear();
    printf("Customer descriptor/mixed-source output: failures=%u\n",failures);
    return failures?1:0;
}
