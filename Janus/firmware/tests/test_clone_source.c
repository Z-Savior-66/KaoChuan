#include "clone_source.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include "customer_rog_1ace_fixture.h"
int main(void)
{
    uint8_t device,dev[18]={18,1},mouse_cfg[]={9,2,18,0,1,1,0,0x80,50,9,4,0,0,0,3,1,2,0};
    uint8_t keyboard_cfg[18],str_a[]={4,3,'A',0},str_b[]={4,3,'B',0};
    const clone_source_t *source;clone_source_reset();
    memcpy(keyboard_cfg,mouse_cfg,18);keyboard_cfg[16]=1;
    clone_source_begin(1,1);clone_set_device_desc(&clone_source_edit(1)->data,dev,18);
    clone_source_config(1,mouse_cfg,18);clone_set_string(&clone_source_edit(1)->data,1,str_a,4);
    clone_source_finish(1,1);source=clone_source_selected(&device);assert(source && device==1);
    {uint32_t generation=source->generation;
     clone_source_begin(2,1);clone_set_device_desc(&clone_source_edit(2)->data,dev,18);
     clone_source_config(2,keyboard_cfg,18);clone_set_string(&clone_source_edit(2)->data,1,str_b,4);
     clone_source_finish(2,1);source=clone_source_selected(&device);
     assert(device==1 && source->generation==generation && clone_get_string(&source->data,1,NULL)[2]=='A');}
    clone_source_begin(1,2);assert(clone_source_edit(1)->data.strings.used==0);
    source=clone_source_selected(&device);assert(device==2 && clone_get_string(&source->data,1,NULL)[2]=='B');
    clone_source_remove(2);assert(!clone_source_selected(&device));
    assert(!clone_source_edit(255));
    clone_source_begin(1,1);clone_source_config(1,customer_rog_1ace_config,sizeof(customer_rog_1ace_config));
    for(unsigned ordinal=0;ordinal<5;ordinal++)assert(clone_source_iface_number(1,ordinal)==customer_rog_1ace_interfaces[ordinal]);
    assert(clone_source_iface_number(1,4)==5);
    puts("PASS: fifth ROG interface maps to USB interface 5, preserving non-contiguous interface numbers");
    {
      clone_ctx_t clone;clone_fallback(&clone);clone_set_config_desc(&clone,mouse_cfg,18);
      clone.dev_desc[14]=255;clone.dev_desc[15]=254;clone.cfg_desc[6]=253;
      assert(clone_serial_index(&clone)==252); /* Serial must not replace an identity/interface string. */
    }
    clone_source_begin(1,1);
    clone_source_report(1,3,1,str_a,4);clone_source_report(1,7,1,str_b,4);
    assert(clone_source_edit(1)->data.mouse_iface==3);
    assert(clone_source_edit(1)->data.rpt_mouse[2]=='A');
    assert(clone_source_edit(1)->data.aux_rpt_count==1);
    assert(clone_source_edit(1)->data.aux_rpt[0].iface==7 &&
           clone_source_edit(1)->data.aux_pool[clone_source_edit(1)->data.aux_rpt[0].offset+2]=='B');
    {
      unsigned ports,order;
      const uint8_t combo[]={9,2,27,0,2,1,0,0x80,50,
          9,4,0,0,0,3,1,2,0,9,4,1,0,0,3,1,1,0};
      uint8_t kcfg[27];memcpy(kcfg,combo,27);kcfg[16]=1;kcfg[25]=2;
      for(ports=0;ports<2;ports++)for(order=0;order<2;order++){
        uint8_t mouse=(uint8_t)(ports?1:2),keyboard=(uint8_t)(ports?2:1),i;
        clone_source_reset();
        for(i=0;i<2;i++){
          uint8_t id=(uint8_t)((i==order)?keyboard:mouse);
          clone_source_begin(id,1);clone_set_device_desc(&clone_source_edit(id)->data,dev,18);
          clone_source_config(id,id==mouse?combo:kcfg,27);
          if(id==keyboard){clone_source_report(id,0,2,str_b,4);clone_source_report(id,1,1,str_b,4);}
          else clone_source_report(id,0,1,str_a,4);
          clone_source_finish(id,1);
        }
        source=clone_source_selected(&device);assert(source && device==mouse && source->data.rpt_mouse[2]=='A');
        clone_source_remove(mouse);source=clone_source_selected(&device);assert(source && device==keyboard);
      }
    }
    puts("PASS: a primary mouse beats a keyboard's secondary mouse interface for either port and insertion order");
    {
      clone_ctx_t clone;clone_emit_plan_t plan;uint16_t n=0;const uint8_t *report;
      const uint8_t mouse_report[]={
        0x05,1,0x09,2,0xA1,1,0x05,9,0x19,1,0x29,8,0x15,0,0x25,1,0x75,1,0x95,8,0x81,2,
        0x05,1,0x09,0x30,0x09,0x31,0x16,0,0x80,0x26,0xFF,0x7F,0x75,16,0x95,2,0x81,6,
        0x09,0x38,0x15,0x81,0x25,0x7F,0x75,8,0x95,1,0x81,6,0x95,1,0x81,1,0xC0};
      const uint8_t nkro_report[]={
        0x05,1,0x09,6,0xA1,1,0x85,2,0x05,7,0x19,0xE0,0x29,0xE7,0x15,0,0x25,1,
        0x75,1,0x95,8,0x81,2,0x19,0,0x29,0x7F,0x75,1,0x95,0x80,0x81,2,0xC0};
      uint8_t config[]={9,2,59,0,2,1,0,0x80,50,
          9,4,0,0,1,3,1,2,0,9,0x21,0x11,1,0,1,0x22,sizeof(mouse_report),0,7,5,0x81,3,8,0,1,
          9,4,1,0,1,3,1,1,0,9,0x21,0x11,1,0,1,0x22,sizeof(nkro_report),0,7,5,0x82,3,32,0,1};
      clone_source_reset();clone_source_begin(2,1);
      clone_set_device_desc(&clone_source_edit(2)->data,dev,18);
      clone_source_config(2,config,sizeof(config));clone_source_report(2,0,1,mouse_report,sizeof(mouse_report));
      clone_source_report(2,1,0,nkro_report,sizeof(nkro_report));
      clone_source_finish(2,1);clone=clone_source_edit(2)->data;
      assert(clone_finalize(&clone,1,255) && clone.has_mouse && !clone.has_kbd);
      assert(clone.ep[1].usage==CLONE_USAGE_AUX);
      report=clone_get_aux_report_desc(&clone,1,&n);
      assert(report && n==sizeof(nkro_report) && !memcmp(report,nkro_report,n));
      assert(clone_add_keyboard_iface(&clone,1,63,1));
      assert(clone.has_kbd && clone.kbd_iface_injected==2 && clone.cfg_desc[4]==3);
      assert(clone_plan_emit(&clone,&plan) && plan.map_valid && plan.mouse_map.report_bits==56);
      assert(clone_ep_for_usage(&clone,CLONE_USAGE_MOUSE)==2 && clone_ep_for_usage(&clone,CLONE_USAGE_KBD)==1);
      puts("PASS: a 16-bit mouse with an opaque secondary keyboard remains cloneable; performance adds a merge keyboard");
    }
    puts("PASS: independent keyboard/mouse profiles, complete-source selection, generation and stale-data removal");return 0;
}
