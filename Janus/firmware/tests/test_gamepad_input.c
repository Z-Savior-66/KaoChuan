#include "hid_report_map.h"
#include "gamepad.h"
#include "state.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
static const uint8_t descriptor[]={
  5,1,9,5,0xA1,1,0x85,1,0x15,0,0x26,255,0,0x75,8,0x95,6,
  9,0x30,9,0x31,9,0x32,9,0x33,9,0x34,9,0x35,0x81,2,
  5,9,0x19,1,0x29,16,0x15,0,0x25,1,0x75,1,0x95,16,0x81,2,
  5,1,9,0x39,0x15,0,0x25,7,0x75,4,0x95,1,0x81,0x42,
  0x75,4,0x95,1,0x81,3,0xC0};
static int16_t axis(const uint8_t *r){return (int16_t)(r[0]|((uint16_t)r[1]<<8));}
int main(void){
  hid_gamepad_map_t map;uint8_t out[20]={0},before[20];
  uint8_t input[]={1,0,255,64,255,0,255,1,2,1};
  assert(hid_parse_gamepad_map(descriptor,sizeof(descriptor),&map));
  assert(map.uses_report_id&&map.button_count==16&&map.hat.found);
  assert(hid_gamepad_decode(&map,input,sizeof(input),out));
  assert(axis(out+6)==-32767&&axis(out+8)==-32767&&axis(out+10)==32767&&axis(out+12)==32767);
  assert(out[4]==64&&out[5]==255&&(out[3]&0x10)&&(out[2]&0x80)&&(out[2]&15)==9);
  memcpy(before,out,20);
  for(unsigned n=0;n<sizeof(input);n++){assert(!hid_gamepad_decode(&map,input,n,out));assert(!memcmp(before,out,20));}
  input[0]=2;assert(!hid_gamepad_decode(&map,input,sizeof(input),out));input[0]=1;
  for(unsigned n=0;n<sizeof(descriptor);n++){hid_gamepad_map_t bad;assert(!hid_parse_gamepad_map(descriptor,n,&bad));}
  input[7]=input[8]=0;input[9]=8;assert(hid_gamepad_decode(&map,input,sizeof(input),out));assert(!out[2]&&!out[3]);
  uint8_t config[GP_CONFIG_BYTES],decoded[GP_CONFIG_BYTES],report[20];gp_input_t in={0};gp_mapper_t mapper={0};
  gp_defaults(config);config[GP_SWAP_KEY]=6;config[GP_KEYS+13]=6;config[GP_SWITCH_INPUTS]=7;config[GP_SWITCH_INPUTS+1]=GP_INPUT_MOUSE_LEFT+3;
  assert(gp_valid(config,sizeof(config))&&gp_required_api(config)==11);assert(gp_decode(config,sizeof(config),decoded)&&!memcmp(config,decoded,sizeof(config)));
  in.keys[0]=6;gp_map(&mapper,config,&in,1,report);assert(mapper.swapped&&(report[3]&0x20));
  in.keys[0]=0;gp_map(&mapper,config,&in,2,report);in.keys[0]=7;gp_map(&mapper,config,&in,3,report);assert(!mapper.swapped);
  gp_map(&mapper,config,&in,4,report);assert(!mapper.swapped);in.keys[0]=0;gp_map(&mapper,config,&in,5,report);
  in.mouse=8;gp_map(&mapper,config,&in,6,report);assert(mapper.swapped);
  uint8_t previous[GP_RESPONSE_CONFIG_BYTES];memcpy(previous,config,sizeof(previous));
  assert(gp_decode(previous,sizeof(previous),decoded));assert(!decoded[GP_SWITCH_INPUTS]&&!decoded[GP_REAL_INPUT_POLICY]);
  for(unsigned policy=0;policy<3;policy++){
    gp_neutral(report);report[10]=0xFF;report[11]=0x7F;gp_merge_real(report,out,policy);
    assert(axis(report+10)==32767);if(policy!=2)assert(report[4]==64&&report[5]==255&&axis(report+6)==-32767);else assert(!report[4]&&!report[5]&&!axis(report+6));
  }
  memset(&in,0,sizeof(in));in.real_gamepad=out;config[GP_LEFT_LIMIT]=50;config[GP_REAL_INPUT_POLICY]=0;gp_map(&mapper,config,&in,10,report);
  assert(axis(report+6)>=-16383&&axis(report+8)>=-16383&&report[4]==64);config[GP_REAL_INPUT_POLICY]=2;
  gp_map(&mapper,config,&in,11,report);assert(!axis(report+6)&&!axis(report+8)&&!report[4]&&!report[5]);
  state_init();state_real_set_gamepad(out);uint8_t cached[20];state_real_gamepad(cached);assert(!memcmp(cached,out,20));
  state_real_set_keyboard(0,(uint8_t[6]){6});state_inj_set_key(7,1);state_real_add_move(40,20,0);state_inj_add_move(3,4);
  state_out_t injected;state_take_injected_output(&injected,1);assert(injected.dx==3&&injected.dy==4&&injected.kbd_keys[0]==7);
  puts("PASS generic gamepad descriptor, bounds, switches, passthrough, legacy config and injection ownership");return 0;
}
