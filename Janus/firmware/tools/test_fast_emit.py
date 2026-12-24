"""Execute actual early-output functions with real state/output/clone modules.
Only endpoint I/O and statistics are mocked. Never opens a device or a UI.
"""
import os
from pathlib import Path
import re
import subprocess
import argparse


def extract(text, name):
    match=re.search(r'(?:static\s+)?\w+\s+'+name+r'\s*\([^;{}]*\)\s*\{',text)
    if not match:raise ValueError('missing '+name)
    end=match.end();depth=1
    while depth:
        depth+=(text[end]=='{')-(text[end]=='}');end+=1
    return text[match.start():end]


def main():
    parser=argparse.ArgumentParser(description=__doc__);parser.add_argument('output',type=Path);args=parser.parse_args()
    root=Path(__file__).resolve().parents[3];user=root/'Janus/firmware/User'
    text=(user/'dev_hid.c').read_text(encoding='utf-8')
    body='\n'.join(extract(text,n) for n in ('dev_hid_gamepad_layout','dev_hid_set_mode','dev_hid_emit','dev_hid_kick_output'))
    scaffold=r'''
#include "hid_output.h"
#include "gamepad.h"
#include "clone_stream.h"
#include "crit.h"
#include "runtime_perf.h"
#include <stdio.h>
#include <string.h>
static uint8_t s_enum=1,s_clone_busy,s_clone_on,s_mode,s_reconfigure_pending;
uint8_t dev_hid_get_mode(void){return s_mode;}
static uint8_t s_gp_config[GP_CONFIG_BYTES];
static uint8_t s_gp_device[18],s_gp_descriptor[49];
static gp_mapper_t s_gp_mapper;
static hid_output_t s_output;
static unsigned checks,failed,sent[8];
static uint8_t ready[8],fail[8],packets[8][512];
#define CHECK(x) do{checks++;if(!(x)){failed++;printf("FAIL line %u: %s\n",__LINE__,#x);}}while(0)
static int output_ready(void*c,uint8_t ep){(void)c;return ep<8 && ready[ep];}
static int output_send(void*c,uint8_t ep,const uint8_t*d,uint16_t n){(void)c;if(fail[ep])return 0;memcpy(packets[ep],d,n);ready[ep]=0;sent[ep]++;return 1;}
void safety_stat_inc_hid_tick(void){}
void safety_stat_inc_real_sent(uint32_t n){(void)n;}
void safety_stat_inc_inj_sent(uint32_t n){(void)n;}
void safety_stat_inc_kbd_sent(uint32_t n){(void)n;}
void dispatch_async_buttons(void){}
static void reset(void){state_init();hid_output_init(&s_output);clone_stream_clear();memset(ready,1,sizeof(ready));memset(fail,0,sizeof(fail));memset(sent,0,sizeof(sent));s_mode=MODE_PERF;s_enum=1;s_reconfigure_pending=0;gp_defaults(s_gp_config);memset(&s_gp_mapper,0,sizeof(s_gp_mapper));s_clone_busy=s_clone_on=0;runtime_perf_init(200000000);}
'''
    tests=r'''
int main(void)
{
    unsigned i;uint32_t perf[RUNTIME_PERF_WORDS];
    reset();state_inj_add_move(5,0);dev_hid_kick_output();CHECK(sent[2]==1 && packets[2][1]==5 && !g_inj.queue_dx);
    state_inj_add_move(7,0);dev_hid_kick_output();CHECK(sent[2]==1 && g_inj.queue_dx==7);
    ready[2]=1;fail[2]=1;dev_hid_kick_output();CHECK(g_inj.queue_dx==7 && sent[2]==1);
    fail[2]=0;dev_hid_emit();CHECK(sent[2]==2 && packets[2][1]==7 && !g_inj.queue_dx);
    puts("PASS: idle endpoint is primed before the timer; busy/failed submissions conserve injection and timer retry");
    reset();g_cfg.smooth_on=1;state_inj_add_move(100,0);dev_hid_kick_output();CHECK(!sent[2] && g_inj.queue_dx==100);
    reset();g_inj.seg_head=2;g_inj.seg[0].dx=5;g_inj.seg[1].dx=6;
    for(i=0;i<100;i++)dev_hid_kick_output();CHECK(!sent[2] && g_inj.seg_tail==0);
    dev_hid_emit();CHECK(sent[2]==1 && g_inj.seg_tail==1 && packets[2][1]==5);
    ready[2]=1;dev_hid_kick_output();CHECK(sent[2]==1 && g_inj.seg_tail==1);
    dev_hid_emit();CHECK(sent[2]==2 && g_inj.seg_tail==2 && packets[2][1]==6);
    reset();g_inj.silent_phase=1;dev_hid_kick_output();CHECK(!sent[2] && g_inj.silent_phase==1);
    reset();s_mode=MODE_PASSTHROUGH;state_inj_add_move(8,0);dev_hid_kick_output();CHECK(!sent[2] && g_inj.queue_dx==8);
    s_mode=MODE_PERF;s_enum=0;dev_hid_kick_output();CHECK(!sent[2] && g_inj.queue_dx==8);
    s_enum=1;s_clone_busy=1;dev_hid_kick_output();CHECK(!sent[2] && g_inj.queue_dx==8);
    puts("PASS: repeated early requests preserve batch cadence, smoothing, silent phases, passthrough and enumeration ownership");
    reset();{
        static const uint8_t descriptor[]={5,1,9,2,0xA1,1,5,9,0x19,1,0x29,8,0x15,0,0x25,1,0x75,1,0x95,8,0x81,2,
          5,1,9,0x30,9,0x31,9,0x38,0x15,0x81,0x25,0x7F,0x75,8,0x95,3,0x81,6,0xC0};
        clone_ctx_t clone={0};hid_mouse_map_t map;uint8_t raw[]={0x80,2,3,4};
        CHECK(hid_parse_mouse_map(descriptor,sizeof(descriptor),&map));
        clone.valid=clone.has_mouse=1;clone.ep_count=1;clone.ep[0].is_in=1;clone.ep[0].real_addr=0x83;clone.ep[0].our_ep=2;clone.ep[0].usage=CLONE_USAGE_MOUSE;
        clone_stream_configure(1,1,&clone,&map);s_clone_on=1;
        CHECK(clone_stream_offer(1,1,0x83,0,raw,sizeof(raw)));
        state_inj_add_move(5,0);dev_hid_kick_output();
        CHECK(sent[2]==1 && packets[2][0]==0x80 && packets[2][1]==7 && packets[2][2]==3 && packets[2][3]==4);
        ready[2]=1;state_inj_add_move(9,0);fail[2]=1;dev_hid_kick_output();CHECK(g_inj.queue_dx==9);
        fail[2]=0;dev_hid_emit();CHECK(sent[2]==2 && packets[2][1]==9 && packets[2][2]==0 && packets[2][3]==0);
        runtime_perf_snapshot(perf);CHECK(perf[8]>=2 && perf[9]>=1);
    }
    reset();CHECK(dev_hid_gamepad_layout()==0);s_mode=MODE_GAMEPAD;CHECK(dev_hid_gamepad_layout()==1);state_inj_add_move(10,0);dev_hid_kick_output();CHECK(!sent[1] && g_inj.queue_dx==10);
    dev_hid_emit();CHECK(sent[1]==1 && packets[1][1]==20 && packets[1][10]!=0 && !g_inj.queue_dx);
    ready[1]=1;for(i=0;i<8;i++)state_tick_1ms();dev_hid_emit();CHECK(sent[1]==2 && !packets[1][10] && !packets[1][11]);
    reset();s_reconfigure_pending=1;state_inj_add_move(9,0);dev_hid_emit();dev_hid_kick_output();CHECK(!sent[1] && !sent[2] && g_inj.queue_dx==9);
    puts("PASS: gamepad uses EP1, returns to neutral and suppresses all output during mode/profile reconfiguration");
    reset();s_mode=MODE_GAMEPAD;s_gp_config[GP_SWAP_KEY]=0x1A;
    state_real_set_buttons(2);state_real_set_keyboard(0,(const uint8_t[6]){0x1A,6,0,0,0,0});
    dev_hid_emit();CHECK(s_gp_mapper.swapped==1);CHECK(dev_hid_gamepad_layout()==3);CHECK((packets[1][3]&0x60)==0x60);
    CHECK(state_real_button_report()==2 && state_real_kbd_keys()[0]==0x1A);
    ready[1]=1;state_inj_add_move(10,0);dev_hid_emit();
    CHECK(packets[1][6]!=0 || packets[1][7]!=0);CHECK(packets[1][10]==0 && packets[1][11]==0);
    CHECK(!g_inj.queue_dx);CHECK(state_real_button_report()==2 && state_real_kbd_keys()[0]==0x1A);
    puts("PASS: mapped/toggled output preserves raw physical hotkeys; software aim movement reaches the mapped mouse stick");
    reset();state_real_set_buttons(2);state_real_set_keyboard(2,(const uint8_t[6]){0x1A,0,0,0,0,0});state_inj_add_move(8,0);
    dev_hid_set_mode(MODE_GAMEPAD);
    CHECK(dev_hid_gamepad_layout()==1);
    CHECK(state_real_button_report()==2 && state_real_kbd_keys()[0]==0x1A && state_real_kbd_mod()==2);
    CHECK(s_reconfigure_pending && !s_enum && !g_inj.queue_dx);dev_hid_emit();CHECK(!sent[1] && !sent[2]);
    puts("PASS: changing USB output mode retains held raw hotkeys, clears old injection and suppresses old endpoint output");
    printf("Actual early output: %u checks, %u failures\n",checks,failed);return failed?1:0;
}
'''
    args.output.mkdir(parents=True,exist_ok=True);source=(args.output/'fast_emit_actual.c').resolve();exe=source.with_suffix('.exe')
    source.write_text(scaffold+'\n'+body+'\n'+tests,encoding='utf-8')
    modules=('state','hid_output','clone_stream','hid_clone','hid_report_map','runtime_perf','hid_diag','gamepad')
    env=dict(os.environ,TEMP=str(args.output.resolve()),TMP=str(args.output.resolve()))
    subprocess.run(['cl.exe','/nologo','/TC','/std:c11','/utf-8','/W4','/MT','/I'+str(user),
                    '/I'+str(root/'Janus/firmware/tests/stubs-lite'),str(source),
                    *[str(user/(m+'.c')) for m in modules],'/Fe:'+str(exe),'/Fo:'+str(args.output.resolve())+os.sep],env=env,check=True)
    raise SystemExit(subprocess.run([str(exe)]).returncode)


if __name__=='__main__':main()
