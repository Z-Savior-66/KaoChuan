/* Actual config codec and safety push logic; mock only Flash/UART/ETH hardware. */
#include "cfg_store.h"
#include "dev_hid.h"
#include "state.h"
#include "safety.h"
#include "proto.h"
#include <windows.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>
static uint8_t persisted_mode;
static unsigned clone_clears;
uint8_t dev_hid_get_mode(void){return persisted_mode;}
void dev_hid_set_mode(uint8_t mode){persisted_mode=mode;}
void dev_hid_clear_clone(void){clone_clears++;}

static uint32_t baud=UART_BAUD_DEFAULT;
static uint8_t ip[4],gw[4],mask[4],applied_rate;
static uint16_t port,applied_timeout;
static unsigned writes,erases,push_count;
static struct {uint8_t cmd,len,payload[8];} pushed[8];
void stub_irq_priority(int irq,unsigned priority){(void)irq;(void)priority;}
void link_log(const char*f,...){(void)f;}
void link_serial_set_baud(uint32_t b){baud=b;}
uint32_t link_serial_get_baud(void){return baud;}
void link_eth_reconfigure(const uint8_t*i,const uint8_t*g,const uint8_t*m,uint16_t p)
{memcpy(ip,i,4);memcpy(gw,g,4);memcpy(mask,m,4);port=p;}
void link_eth_get_config(uint8_t*i,uint8_t*g,uint8_t*m,uint16_t*p)
{memcpy(i,ip,4);memcpy(g,gw,4);memcpy(m,mask,4);*p=port;}
void dev_hid_set_rate(uint8_t rate){applied_rate=rate;}
void dispatch_set_inject_timeout(uint16_t timeout){applied_timeout=timeout;g_cfg.inject_timeout_ms=timeout;}
void FLASH_Unlock(void){}
void FLASH_Lock(void){}
FLASH_Status FLASH_ErasePage(uint32_t address)
{assert(address==CFG_FLASH_ADDR);memset((void*)(uintptr_t)address,255,4096);erases++;return FLASH_COMPLETE;}
FLASH_Status FLASH_ProgramWord(uint32_t address,uint32_t word)
{assert(address>=CFG_FLASH_ADDR && address<CFG_FLASH_ADDR+4096);memcpy((void*)(uintptr_t)address,&word,4);writes++;return FLASH_COMPLETE;}
void link_broadcast(uint8_t cmd,uint8_t seq,const uint8_t*payload,uint8_t length)
{(void)seq;assert(push_count<8 && length<=8);pushed[push_count].cmd=cmd;pushed[push_count].len=length;
 memcpy(pushed[push_count++].payload,payload,length);}
int main(void)
{
    void *allocation=VirtualAlloc((void*)(uintptr_t)(CFG_FLASH_ADDR & ~65535u),65536,MEM_RESERVE|MEM_COMMIT,PAGE_READWRITE);
    void *flash=(void*)(uintptr_t)CFG_FLASH_ADDR;
    assert(allocation==(void*)(uintptr_t)(CFG_FLASH_ADDR & ~65535u));memset(allocation,255,65536);
    state_init();cfg_store_apply();assert(!cfg_store_valid() && baud==6000000 && applied_timeout==500 && applied_rate==RATE_8K);
    assert(g_cfg.ident_mode==IDENT_CLONE && persisted_mode==MODE_PERF && clone_clears==0);
    puts("PASS: empty Flash requests automatic clone in performance mode without erasing configuration");
    assert(writes==0 && erases==0);
    g_cfg.pass_mode=PASS_MOUSE_ONLY;g_cfg.rate=RATE_2K;g_cfg.smooth_on=1;g_cfg.smooth_steps=4;g_cfg.smooth_maxstep=2;
    g_cfg.inject_timeout_ms=123;g_cfg.kbd_hold_guard_ms=777;baud=3000000;
    g_cfg.ident_mode=IDENT_CLONE;persisted_mode=MODE_PASSTHROUGH;
    {uint8_t i[4]={10,1,2,3},g[4]={10,1,2,1},m[4]={255,255,255,0};link_eth_reconfigure(i,g,m,19000);}
    cfg_store_save();assert(cfg_store_valid() && erases==1 && writes>0);
    {
        uint8_t *stored=(uint8_t*)flash;uint16_t crc;
        stored[4]=0x10;stored[5]=1; /* A v1.10 saved record must still restore clone mode. */
        crc=proto_crc16(stored,(uint16_t)(stored[6]|((uint16_t)stored[7]<<8)));
        stored[40]=(uint8_t)crc;stored[41]=(uint8_t)(crc>>8);
    }
    state_init();baud=6000000;memset(ip,0,4);applied_timeout=500;
    cfg_store_apply();assert(cfg_store_valid() && g_cfg.pass_mode==PASS_MOUSE_ONLY && applied_rate==RATE_2K);
    assert(baud==3000000 && g_cfg.smooth_steps==4 && g_cfg.smooth_maxstep==2);
    assert(applied_timeout==123 && g_cfg.kbd_hold_guard_ms==777 && ip[0]==10 && ip[3]==3 && port==19000);
    assert(g_cfg.ident_mode==IDENT_CLONE && persisted_mode==MODE_PASSTHROUGH && clone_clears==0);
    puts("PASS: saved clone identity and passthrough mode survive reload; clone is not forcibly cleared");
    puts("PASS: save/reload restores all fields and applies persisted timeout to the live dispatcher");
    ((uint8_t*)flash)[24]^=1u;cfg_store_apply();assert(!cfg_store_valid() && baud==6000000 && applied_timeout==500);
    assert(erases==1);puts("PASS: corrupted configuration falls back without writing Flash during boot");
    cfg_store_reset();cfg_store_apply();assert(!cfg_store_valid() && erases==2 && g_cfg.pass_mode==PASS_BOTH);
    assert(g_cfg.ident_mode==IDENT_CLONE && persisted_mode==MODE_PERF);
    g_cfg.ident_mode=IDENT_LOCAL;persisted_mode=MODE_PERF;cfg_store_save();
    state_init();cfg_store_apply();assert(cfg_store_valid() && g_cfg.ident_mode==IDENT_LOCAL && clone_clears==1);
    puts("PASS: an explicitly saved local identity is respected and clears a previous clone");
    {
        uint8_t gp[GP_CONFIG_BYTES],restored[GP_CONFIG_BYTES];gp_defaults(gp);gp_set_parameter(gp,GP_GAIN_LO,409600);gp[gp_second_offset(12)]=0x09;gp_set_parameter(gp,GP_RETURN_MS,2000);
        gp[GP_LEFT_LIMIT]=40;gp[GP_RIGHT_LIMIT]=80;gp[GP_RANDOM_ENABLED]=1;gp[GP_RANDOM_MIN]=70;gp[GP_RANDOM_MAX]=80;
        gp_response_set_parameter(gp+GP_SWITCHED_RESPONSE,GPR_GAIN,923);gp[GP_SWITCHED_RESPONSE+GPR_DEADZONE]=0;gp[GP_SWITCHED_RESPONSE+GPR_SMOOTH]=3;
        gp[GP_SWITCH_INPUTS]=0x35;gp[GP_SWITCH_INPUTS+1]=GP_INPUT_MOUSE_LEFT+3;gp[GP_REAL_INPUT_POLICY]=1;
        for(unsigned i=0;i<GP_SWAP_DELAY_COUNT;i++)proto_put_u16(gp+GP_SWAP_DELAY+2*i,(uint16_t)(i?i*333:5000));
        gp[GP_X_SECOND]=4;gp[GP_X_THIRD]=5;gp[GP_FORCE_NORMAL]=0x3a;gp[GP_FORCE_SWAPPED]=0x3b;
        assert(dev_hid_gamepad_set(gp,sizeof(gp)));persisted_mode=MODE_GAMEPAD;cfg_store_save();
        gp_defaults(restored);dev_hid_gamepad_set(restored,sizeof(restored));persisted_mode=MODE_PERF;
        cfg_store_apply();dev_hid_gamepad_get(restored);
        assert(persisted_mode==MODE_GAMEPAD && !memcmp(gp,restored,sizeof(gp)));
        /* A version-1 Flash extension must load without reading past its old CRC. */
        {uint8_t *extension=(uint8_t*)flash+64;gp_defaults(gp);gp[GP_MOUSE_SMOOTH]=0;gp[GP_GAIN_LO]=202;gp_response_get(gp,0,gp+GP_SWITCHED_RESPONSE);memcpy(extension+4,gp,GP_BASE_BYTES);extension[3]=1;
         proto_put_u16(extension+4+GP_BASE_BYTES,proto_crc16(extension,4+GP_BASE_BYTES));cfg_store_apply();dev_hid_gamepad_get(restored);assert(!memcmp(gp,restored,sizeof(gp)));}
        {uint8_t *extension=(uint8_t*)flash+64;gp[GP_MOUSE_SMOOTH]=8;gp_response_get(gp,0,gp+GP_SWITCHED_RESPONSE);memcpy(extension+4,gp,GP_LEGACY_CONFIG_BYTES);extension[3]=2;
         proto_put_u16(extension+4+GP_LEGACY_CONFIG_BYTES,proto_crc16(extension,4+GP_LEGACY_CONFIG_BYTES));cfg_store_apply();dev_hid_gamepad_get(restored);assert(!memcmp(gp,restored,sizeof(gp)));}
        {uint8_t *extension=(uint8_t*)flash+64;gp_response_set_parameter(gp+GP_SWITCHED_RESPONSE,GPR_GAIN,321);memcpy(extension+4,gp,GP_RESPONSE_CONFIG_BYTES);extension[3]=3;
         proto_put_u16(extension+4+GP_RESPONSE_CONFIG_BYTES,proto_crc16(extension,4+GP_RESPONSE_CONFIG_BYTES));cfg_store_apply();dev_hid_gamepad_get(restored);assert(!memcmp(gp,restored,sizeof(gp)));}
        {uint8_t *extension=(uint8_t*)flash+64;gp[GP_SWITCH_INPUTS]=0x35;gp[GP_SWAP_DELAY]=gp[GP_SWAP_DELAY+1]=0;memcpy(extension+4,gp,GP_INPUT_CONFIG_BYTES);extension[3]=4;
         proto_put_u16(extension+4+GP_INPUT_CONFIG_BYTES,proto_crc16(extension,4+GP_INPUT_CONFIG_BYTES));cfg_store_apply();dev_hid_gamepad_get(restored);assert(!memcmp(gp,restored,sizeof(gp)));}
        {uint8_t *extension=(uint8_t*)flash+64;proto_put_u16(gp+GP_SWAP_DELAY,321);memcpy(extension+4,gp,GP_UNIFORM_DELAY_CONFIG_BYTES);extension[3]=5;
         proto_put_u16(extension+4+GP_UNIFORM_DELAY_CONFIG_BYTES,proto_crc16(extension,4+GP_UNIFORM_DELAY_CONFIG_BYTES));
         cfg_store_apply();dev_hid_gamepad_get(restored);for(unsigned i=0;i<GP_SWAP_DELAY_COUNT;i++)assert(proto_get_u16(restored+GP_SWAP_DELAY+2*i)==321);}
        {uint8_t *extension=(uint8_t*)flash+64;for(unsigned i=0;i<GP_SWAP_DELAY_COUNT;i++)proto_put_u16(gp+GP_SWAP_DELAY+2*i,(uint16_t)(i*100));memcpy(extension+4,gp,GP_DELAY_CONFIG_BYTES);extension[3]=6;
         proto_put_u16(extension+4+GP_DELAY_CONFIG_BYTES,proto_crc16(extension,4+GP_DELAY_CONFIG_BYTES));cfg_store_apply();dev_hid_gamepad_get(restored);assert(!memcmp(gp,restored,sizeof(gp)));}
        ((uint8_t*)flash)[68+GP_GAIN_LO]^=1;cfg_store_apply();dev_hid_gamepad_get(restored);
        gp_defaults(gp);assert(gp_valid(restored,sizeof(restored)) && !memcmp(gp,restored,sizeof(gp)));
        puts("PASS: gamepad mode/config extension survives save/reload; extension CRC failure falls back to validated defaults");
        puts("PASS: Flash v7 X sources/force keys/delays roundtrip and legacy v1/v2/v3/v4/v5/v6 migration");
    }
    VirtualFree(allocation,0,MEM_RELEASE);

    state_init();safety_init();g_cfg.sub_async=1;assert(safety_reports_changed());
    state_real_set_buttons(2);state_inj_set_buttons(4);
    {uint8_t keys[6]={4};state_real_set_keyboard(2,keys);}
    state_mask_set_button(2,1);state_mask_set_keyboard_all(1000);
    assert(safety_reports_changed() && push_count==2);
    assert(pushed[0].cmd==ASYNC_BUTTON && pushed[0].len==2 && pushed[0].payload[0]==2 && pushed[0].payload[1]==4);
    assert(pushed[1].cmd==ASYNC_KEY && pushed[1].len==7 && pushed[1].payload[0]==2 && pushed[1].payload[1]==4);
    puts("PASS: simultaneous button/key changes push separate unfiltered reports with 7-byte keyboard payload");
    g_cfg.sub_async=0;push_count=0;state_real_set_buttons(0);assert(!safety_reports_changed() && !push_count);
    puts("PASS: unsubscribed physical changes produce no push traffic");
    return 0;
}

#include "gamepad.h"
static uint8_t mock_gp_config[GP_CONFIG_BYTES];
uint8_t dev_hid_gamepad_set(const uint8_t *c,uint16_t n){return gp_decode(c,n,mock_gp_config);}
void dev_hid_gamepad_get(uint8_t c[GP_CONFIG_BYTES]){if(!mock_gp_config[0])gp_defaults(mock_gp_config);memcpy(c,mock_gp_config,GP_CONFIG_BYTES);}
