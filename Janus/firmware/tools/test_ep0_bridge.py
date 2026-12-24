"""Execute the real dev_hid EP0 bridge and clone_control against fake registers.

Extracts the actual functions, not copies of their implementations. No device
is opened. MSVC is required. Passing the archived v1.12 source reproduces the
missing cached-descriptor bridge, while the current source exercises packet
payloads, software toggles, status OUT, cancellation and forwarding.
"""
import argparse
import os
from pathlib import Path
import re
import subprocess


def extract(text,name):
    match=re.search(r'(?:static\s+)?(?:void|uint8_t|int)\s+'+name+r'\s*\([^;{}]*\)\s*\{',text)
    if not match:return None
    end=match.end();depth=1
    while depth:
        depth+=(text[end]=='{')-(text[end]=='}');end+=1
    return text[match.start():end]


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('source',type=Path)
    p.add_argument('output',type=Path)
    args=p.parse_args()
    root=Path(__file__).resolve().parents[3]
    text=args.source.read_text(encoding='utf-8')
    names=('dev_hid_control_reset','control_descriptor_is_local','reset_cloned_endpoint','cloned_interface','control_request','control_prime',
           'dev_hid_control_setup','dev_hid_control_out','dev_hid_control_in_done')
    functions=[]
    for name in names:
        function=extract(text,name)
        if function:functions.append(function)
        elif name=='control_request':
            functions.append('static int control_request(uint8_t d,const uint8_t s[8],uint8_t *p,uint16_t *n,uint32_t job){return clone_usb_step(d,s,p,n,job);}')
        elif name not in ('control_descriptor_is_local','reset_cloned_endpoint','cloned_interface'):raise RuntimeError('missing '+name)
    if 'static uint8_t control_request(' in text:
        functions = [f.replace('static uint8_t control_request(uint8_t device,const uint8_t setup[8],uint8_t *data,uint16_t *length)',
                               'static int control_request(uint8_t device,const uint8_t setup[8],uint8_t *data,uint16_t *length,uint32_t job)')
                     .replace('clone_usb_request(device,setup,data,length)','clone_usb_step(device,setup,data,length,job)')
                     for f in functions]
    scaffold=r'''
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "clone_control.h"
#include "hid_clone.h"
#include "crit.h"
#undef USBHSD
static struct {uint8_t UEP0_TX_CTRL,UEP0_RX_CTRL;uint16_t UEP0_TX_LEN;
                uint16_t UEP_TX_TOG_AUTO,UEP_RX_TOG_AUTO;
                uint8_t UEP1_RX_CTRL,rx_rest[27];} registers;
#define USBHSD (&registers)
static uint8_t tx_reg[8];
#define USBHSD_UEP_TXCTRL(ep) tx_reg[(ep)]
#define USBHS_UEP_T_TOG_DATA0 0u
#define USBHS_UEP_T_TOG_DATA1 4u
#define USBHS_UEP_R_TOG_DATA1 4u
#define USBHS_UEP_T_RES_MASK 3u
#define USBHS_UEP_R_RES_MASK 3u
#define USBHS_UEP_T_RES_ACK 2u
#define USBHS_UEP_R_RES_ACK 2u
#define USBHS_UEP_T_RES_STALL 1u
#define USBHS_UEP_R_RES_STALL 1u
#define USBHS_UEP_T_RES_NAK 0u
#define USBHS_UEP_R_RES_NAK 0u
static uint8_t USBHS_EP0_Buf[64],dev[18],cfg[91],hid[9],report[512],serial_string[50];
static uint16_t report_size=512;
static uint8_t s_mode=MODE_PASSTHROUGH,s_serial_index=255,s_source_device=2;
static uint32_t s_source_generation=3,s_usb_setup_count;
static uint8_t s_usb_last_setup[8],s_ep_tx_toggle,s_ep_rx_toggle,s_control_owned,s_control_halt_ep;
static clone_ctx_t s_clone;
static unsigned checks,failed,proxy_calls,source_active=1;
static uint8_t mps=8;
static uint8_t real_reset,out_reset,in_reset,fail_request;
static uint8_t missing_report,proxy_setup[8],feature[20];
#define CHECK(c) do{checks++;if(!(c)){failed++;printf("FAIL %d: %s\n",__LINE__,#c);}}while(0)
static uint32_t state_now_ms(void){return 0;}
static uint8_t dev_hid_clone_active(void){return (uint8_t)source_active;}
static uint8_t dev_hid_ep0_size(void){return mps;}
static const uint8_t *dev_hid_dev_desc(void){return dev;}
static const uint8_t *dev_hid_cfg_desc(uint16_t *n){*n=sizeof(cfg);return cfg;}
static const uint8_t *dev_hid_hid_desc_for_iface(uint8_t i,uint16_t *n){*n=sizeof(hid);return i<4?hid:NULL;}
static const uint8_t *dev_hid_report_desc_for_iface(uint8_t i,uint16_t *n){*n=report_size;return i<4 && !missing_report?report:NULL;}
static const uint8_t *dev_hid_string_desc(uint8_t i,uint16_t *n){*n=sizeof(serial_string);return i==255?serial_string:NULL;}
static void clone_usb_reset_toggle(uint8_t device,uint8_t ep){CHECK(device==2);real_reset=ep;}
static void clone_out_clear_halt(uint8_t ep){out_reset=ep;}
static void clone_stream_flush_endpoint(uint8_t ep){in_reset=ep;}
static int clone_usb_step(uint8_t d,const uint8_t s[8],uint8_t *p,uint16_t *n,uint32_t job){
    CHECK(d==2 && clone_control_is_current(job));proxy_calls++;memcpy(proxy_setup,s,8);
    if(fail_request)return 1;
    if(s[0]==0x21 && s[1]==9 && s[3]==3 && *n==sizeof(feature)){memcpy(feature,p,*n);return 0;}
    if(s[0]==0xA1 && s[1]==1 && s[3]==3 && *n==sizeof(feature)){memcpy(p,feature,*n);return 0;}
    if(*n>11)*n=11;memset(p,0xB9,*n);return 0;
}
'''
    tests=r'''
static void reset_case(uint8_t packet_size){
    clone_control_abort();memset(&registers,0,sizeof(registers));memset(&s_clone,0,sizeof(s_clone));
    s_control_owned=0;s_mode=MODE_PASSTHROUGH;mps=packet_size;proxy_calls=0;source_active=1;
    real_reset=out_reset=in_reset=fail_request=missing_report=0;
    for(unsigned i=0;i<sizeof(dev);i++)dev[i]=(uint8_t)(i+1);dev[0]=18;dev[1]=1;dev[7]=mps;
    for(unsigned i=0;i<sizeof(cfg);i++)cfg[i]=(uint8_t)(i^0x47);
    for(unsigned i=0;i<sizeof(hid);i++)hid[i]=(uint8_t)(i^0x79);
    for(unsigned i=0;i<sizeof(report);i++)report[i]=(uint8_t)(i^0xA5);
    for(unsigned i=0;i<sizeof(serial_string);i++)serial_string[i]=(uint8_t)(i^0xE7);
    report_size=512;
}
static void finish_read(const uint8_t *expected,unsigned size,unsigned wanted,unsigned expected_proxy){
    unsigned offset=0,packets=0,zero_packets=0;uint8_t toggle=4;
    clone_control_task(2,3,0,control_request);control_prime();
    while(clone_control_phase()==CC_IN_FLIGHT && packets<100){
        unsigned n=USBHSD->UEP0_TX_LEN;
        CHECK((USBHSD->UEP0_TX_CTRL&3)==USBHS_UEP_T_RES_ACK);
        CHECK((USBHSD->UEP0_TX_CTRL&4)==toggle);
        CHECK((USBHSD->UEP0_RX_CTRL&7)==(USBHS_UEP_R_TOG_DATA1|USBHS_UEP_R_RES_ACK));
        CHECK(n<=mps);CHECK(offset+n<=size);
        if(n && offset+n<=size)CHECK(!memcmp(USBHS_EP0_Buf,expected+offset,n));
        if(!n)zero_packets++;
        offset+=n;packets++;
        /* Extra main-loop polls cannot enqueue or overwrite another packet. */
        control_prime();CHECK(USBHSD->UEP0_TX_LEN==n);
        CHECK(dev_hid_control_in_done());toggle^=4;
    }
    CHECK(offset==size);
    CHECK(zero_packets==((size<wanted && size%mps==0)?1u:0u));
    CHECK(clone_control_phase()==CC_STATUS_OUT);
    CHECK((USBHSD->UEP0_RX_CTRL&7)==6);
    CHECK(dev_hid_control_out(NULL,0));
    CHECK(clone_control_phase()==CC_IDLE);CHECK(!s_control_owned);
    CHECK(proxy_calls==expected_proxy);
}
static int begin_read(uint8_t type,uint8_t index,unsigned wanted,uint8_t iface){
    uint8_t setup[8]={type==0x21||type==0x22?0x81:0x80,6,index,type,iface,0,(uint8_t)wanted,(uint8_t)(wanted>>8)};
    int handled=dev_hid_control_setup(setup);
    CHECK(handled==1);
    return handled;
}
int main(void){
    const uint8_t sizes[4]={8,16,32,64};
    for(unsigned k=0;k<4;k++){
        reset_case(sizes[k]);if(begin_read(1,0,64,0))finish_read(dev,18,64,0);
        reset_case(sizes[k]);if(begin_read(1,0,8,0))finish_read(dev,8,8,0);
        reset_case(sizes[k]);if(begin_read(2,0,255,0))finish_read(cfg,sizeof(cfg),255,0);
        reset_case(sizes[k]);if(begin_read(2,0,9,0))finish_read(cfg,9,9,0);
        reset_case(sizes[k]);if(begin_read(0x21,0,9,2))finish_read(hid,sizeof(hid),9,0);
        reset_case(sizes[k]);if(begin_read(0x22,0,512,2))finish_read(report,512,512,0);
        reset_case(sizes[k]);report_size=128;if(begin_read(0x22,0,255,2))finish_read(report,128,255,0);
        reset_case(sizes[k]);s_mode=MODE_PERF;
        if(begin_read(3,255,255,9))finish_read(serial_string,sizeof(serial_string),255,0);
        reset_case(sizes[k]);s_mode=MODE_PERF;s_clone.kbd_iface_injected=3;
        if(begin_read(0x22,0,512,3))finish_read(report,512,512,0);
        reset_case(sizes[k]);
        if(begin_read(1,0,64,0)){
            clone_control_task(2,3,0,control_request);control_prime();
            CHECK(dev_hid_control_out(NULL,0));CHECK(!s_control_owned);CHECK(clone_control_phase()==CC_IDLE);
            if(begin_read(2,0,9,0))finish_read(cfg,9,9,0);
        }
        reset_case(sizes[k]);
        if(begin_read(1,0,64,0)){
            clone_control_task(2,3,0,control_request);control_prime();
            if(begin_read(2,0,9,0))finish_read(cfg,9,9,0);
        }
        reset_case(sizes[k]);
        if(begin_read(0x22,0,32,99)){
            clone_control_task(2,3,0,control_request);control_prime();
            CHECK(clone_control_phase()==CC_ERROR);CHECK((USBHSD->UEP0_TX_CTRL&3)==1);CHECK(proxy_calls==0);
        }
        reset_case(sizes[k]);
        if(begin_read(1,1,64,0)){
            clone_control_task(2,3,0,control_request);control_prime();
            CHECK(clone_control_phase()==CC_ERROR);CHECK(proxy_calls==0);
        }
        reset_case(sizes[k]);{
            uint8_t setup[8]={0xC0,0xA1,0,0,0,0,32,0},expected[11];memset(expected,0xB9,11);
            CHECK(dev_hid_control_setup(setup));finish_read(expected,11,32,1);
        }
        reset_case(sizes[k]);source_active=0;{
            uint8_t setup[8]={0x80,6,0,1,0,0,64,0};CHECK(!dev_hid_control_setup(setup));
        }
    }
#if TEST_V127
    reset_case(64);
    s_clone.ep_count=1;s_clone.ep[0].real_addr=4;s_clone.ep[0].our_ep=6;
    {
        uint8_t halt[8]={0x02,1,0,0,6,0,0,0};
        uint8_t status[8]={0x82,0,0,0,6,0,2,0},stalled[2]={1,0},ready[2]={0,0};
        registers.rx_rest[19]=USBHS_UEP_R_RES_STALL;
        CHECK(dev_hid_control_setup(status));finish_read(stalled,2,2,0);
        fail_request=1;CHECK(dev_hid_control_setup(halt));
        clone_control_task(2,3,0,control_request);control_prime();
        CHECK(!out_reset && !real_reset && clone_control_phase()==CC_ERROR);
        fail_request=0;CHECK(dev_hid_control_setup(halt));
        clone_control_task(2,3,0,control_request);control_prime();
        CHECK(out_reset==6 && real_reset==4 && clone_control_phase()==CC_STATUS_IN_FLIGHT);
        CHECK(dev_hid_control_setup(status));finish_read(ready,2,2,2);
        halt[4]=7;CHECK(dev_hid_control_setup(halt));
        CHECK((USBHSD->UEP0_TX_CTRL&3)==USBHS_UEP_T_RES_STALL && proxy_calls==2);
    }
    {
        uint8_t iface[]={9,4,2,0,1,3,0,0,0,7,5,6,3,8,0,1};
        uint8_t setup[8]={0x01,11,1,0,2,0,0,0};
        memcpy(s_clone.cfg_desc,iface,sizeof(iface));s_clone.cfg_len=sizeof(iface);
        CHECK(dev_hid_control_setup(setup));
        CHECK((USBHSD->UEP0_TX_CTRL&3)==USBHS_UEP_T_RES_STALL && proxy_calls==2);
        setup[2]=0;out_reset=real_reset=0;CHECK(dev_hid_control_setup(setup));
        clone_control_task(2,3,0,control_request);control_prime();
        CHECK(out_reset==6 && real_reset==4 && clone_control_phase()==CC_STATUS_IN_FLIGHT);
    }
#endif
#if TEST_V128
    for(unsigned k=0;k<4;k++){
        static const uint8_t languages[]={6,3,4,8,9,4};
        uint8_t name[254]={254,3},expected_live[11],string_setup[]={0x80,6,191,3,4,8,0,16};
        memset(expected_live,0xB9,sizeof(expected_live));
        for(unsigned i=2;i<sizeof(name);i++)name[i]=(uint8_t)(i^0x8A);
        reset_case(sizes[k]);s_clone.valid=1;
        CHECK(clone_set_string(&s_clone,0,languages,sizeof(languages)));
        CHECK(clone_set_string(&s_clone,191,name,sizeof(name)));
        CHECK(dev_hid_control_setup(string_setup));finish_read(name,sizeof(name),4096,0);
        string_setup[6]=2;string_setup[7]=0;
        CHECK(dev_hid_control_setup(string_setup));finish_read(name,2,2,0);
        string_setup[4]=9;string_setup[5]=4;string_setup[6]=255;
        CHECK(dev_hid_control_setup(string_setup));finish_read(expected_live,11,255,1);
        CHECK(!memcmp(proxy_setup,string_setup,8));
        string_setup[2]=192;string_setup[4]=4;string_setup[5]=8;
        CHECK(dev_hid_control_setup(string_setup));finish_read(expected_live,11,255,2);
        CHECK(!memcmp(proxy_setup,string_setup,8));
        string_setup[2]=0;string_setup[4]=string_setup[5]=0;
        CHECK(dev_hid_control_setup(string_setup));finish_read(languages,sizeof(languages),255,2);
        string_setup[2]=0xEE;fail_request=1;
        CHECK(dev_hid_control_setup(string_setup));
        clone_control_task(2,3,0,control_request);control_prime();
        CHECK(clone_control_phase()==CC_ERROR && proxy_calls==3);
        CHECK(!memcmp(proxy_setup,string_setup,8));

        reset_case(sizes[k]);
        if(begin_read(0x22,0,4096,2))finish_read(report,512,4096,0);
        reset_case(sizes[k]);missing_report=1;
        const uint8_t iface[]={9,4,3,0,1,3,0,0,0};
        memcpy(s_clone.cfg_desc,iface,sizeof(iface));s_clone.cfg_len=sizeof(iface);
        if(begin_read(0x22,0,32,3))finish_read(expected_live,11,32,1);
        CHECK(proxy_setup[4]==3 && proxy_setup[3]==0x22);

        uint8_t set[]={0x21,9,0x11,3,3,0,sizeof(feature),0};
        uint8_t get[]={0xA1,1,0x11,3,3,0,sizeof(feature),0},sent[sizeof(feature)];
        for(unsigned i=0;i<sizeof(sent);i++)sent[i]=(uint8_t)(i+0x11);
        CHECK(dev_hid_control_setup(set) && clone_control_phase()==CC_OUT);
        for(unsigned offset=0;offset<sizeof(sent);) {
            unsigned count=sizeof(sent)-offset;if(count>mps)count=mps;
            CHECK(dev_hid_control_out(sent+offset,(uint16_t)count));offset+=count;
        }
        clone_control_task(2,3,0,control_request);control_prime();
        CHECK(!memcmp(proxy_setup,set,8) && !memcmp(feature,sent,sizeof(sent)));
        CHECK(clone_control_phase()==CC_STATUS_IN_FLIGHT && USBHSD->UEP0_TX_LEN==0);
        CHECK(dev_hid_control_in_done() && clone_control_phase()==CC_IDLE);
        CHECK(dev_hid_control_setup(get));finish_read(sent,sizeof(sent),sizeof(sent),3);
        CHECK(!memcmp(proxy_setup,get,8));
    }
#endif
    printf("Actual EP0 bridge: %u checks, %u failures\n",checks,failed);return failed?1:0;
}
'''
    args.output.mkdir(parents=True,exist_ok=True)
    source=(args.output/'ep0_actual.c').resolve();exe=source.with_suffix('.exe')
    source.write_text(('#define TEST_V128 1\n' if 'clone_string_for_language' in text else '')+
                      ('#define TEST_V127 1\n' if 'static uint8_t cloned_interface' in text else '')+
                      scaffold+'\n'+'\n\n'.join(functions)+'\n'+tests,encoding='utf-8')
    env=dict(os.environ,TEMP=str(args.output.resolve()),TMP=str(args.output.resolve()))
    subprocess.run(['cl.exe','/nologo','/TC','/std:c11','/W4','/utf-8','/MT',
                    '/I'+str(root/'Janus/firmware/User'),'/I'+str(root/'Janus/firmware/tests/stubs-lite'),
                    str(source),str(root/'Janus/firmware/User/clone_control.c'),
                    str(root/'Janus/firmware/User/hid_clone.c'),str(root/'Janus/firmware/User/hid_report_map.c'),
                    '/Fe:'+str(exe),'/Fo:'+str(args.output.resolve())+os.sep],check=True,env=env)
    raise SystemExit(subprocess.run([str(exe)],check=False).returncode)


if __name__=='__main__':main()
