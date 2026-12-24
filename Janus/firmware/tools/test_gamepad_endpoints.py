"""Run actual endpoint initialization with register substitutes, without hardware.

Checks EP0 survives both initialization and repeated bus resets, descriptor IN
and SETUP OUT remain enabled, and gamepad DMA/endpoint directions are correct.
"""
import argparse
import os
from pathlib import Path
import subprocess
import re


def extract(text,name):
    match=re.search(r'(?:static\s+)?\w+\s+'+name+r'\s*\([^;{}]*\)\s*\{',text)
    if not match:raise ValueError('missing '+name)
    end=match.end();depth=1
    while depth:
        depth+=(text[end]=='{')-(text[end]=='}');end+=1
    return text[match.start():end]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('output', type=Path)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[3]
    text = (root/'Janus/firmware/User/dev_hid.c').read_text(encoding='utf-8')
    code = '\n'.join(extract(text, name) for name in ('arm_one', 'dev_hid_arm_endpoints'))
    scaffold = r'''
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "gamepad.h"
#include "app_cfg.h"
#define USBHS_UEP0_T_EN 1u
#define USBHS_UEP0_R_EN 1u
#define USBHS_UEP1_T_EN 2u
#define USBHS_UEP2_T_EN 4u
#define USBHSD_UEP_TX_EN(ep) (1u<<(ep))
#define USBHSD_UEP_RX_EN(ep) (1u<<(ep))
#define USBHS_UEP_T_RES_NAK 0u
#define USBHS_UEP_R_RES_NAK 0u
#define USBHS_UEP_R_RES_ACK 2u
typedef struct {
    uint16_t UEP_TX_EN,UEP_RX_EN,UEP_TX_TOG_AUTO,UEP_RX_TOG_AUTO,UEP_TX_ISO,UEP_RX_ISO;
    uint16_t UEP1_MAX_LEN,UEP2_MAX_LEN,UEP3_MAX_LEN,UEP4_MAX_LEN,UEP5_MAX_LEN,UEP6_MAX_LEN,UEP7_MAX_LEN;
    uint8_t UEP1_TX_CTRL,UEP2_TX_CTRL,UEP3_TX_CTRL,UEP4_TX_CTRL,UEP5_TX_CTRL,UEP6_TX_CTRL,UEP7_TX_CTRL;
    uint8_t UEP1_RX_CTRL,pad1[3],UEP2_RX_CTRL,pad2[3],UEP3_RX_CTRL,pad3[3],UEP4_RX_CTRL,pad4[3],UEP5_RX_CTRL,pad5[3],UEP6_RX_CTRL,pad6[3],UEP7_RX_CTRL;
} Registers;
static Registers registers;
#undef USBHSD
#define USBHSD (&registers)
static uint32_t tx_dma[8],rx_dma[8];
#define USBHSD_UEP_TXDMA(ep) tx_dma[ep]
#define USBHSD_UEP_RXDMA(ep) rx_dma[ep]
static uint8_t s_ep_in[7][64],s_ep_out[7][64];
static uint8_t s_mode,s_arm_count;
typedef struct {uint8_t ep,is_in,attr;uint16_t mps;uint8_t usage;} clone_arm_t;
static clone_arm_t s_arm[8];
static uint32_t crit_enter(void){return 0;}
static void crit_exit(uint32_t unused){(void)unused;}
static int clone_out_ready(uint8_t ep){(void)ep;return 0;}
static unsigned checks,failures;
#define CHECK(c) do{checks++;if(!(c)){failures++;printf("FAIL line %u: %s\n",__LINE__,#c);}}while(0)
'''
    tests = r'''
int main(void) {
    uint8_t device[18],config[49];
    /* Replay the vendor's endpoint-enable initialization before its callback. */
    for(unsigned reset=0;reset<8;reset++) {
        memset(&registers,0,sizeof(registers));
        registers.UEP_TX_EN=USBHS_UEP0_T_EN|USBHS_UEP1_T_EN|USBHS_UEP2_T_EN;
        registers.UEP_RX_EN=USBHS_UEP0_R_EN;
        s_mode=MODE_GAMEPAD;dev_hid_arm_endpoints();
        CHECK(registers.UEP_TX_EN&USBHS_UEP0_T_EN); /* Device descriptor response. */
        CHECK(registers.UEP_RX_EN&USBHS_UEP0_R_EN); /* GET_DESCRIPTOR SETUP packet. */
        CHECK(registers.UEP_TX_EN==(USBHS_UEP0_T_EN|USBHSD_UEP_TX_EN(1)));
        CHECK(registers.UEP_RX_EN==(USBHS_UEP0_R_EN|USBHSD_UEP_RX_EN(2)));
        CHECK(registers.UEP1_MAX_LEN==32 && registers.UEP2_MAX_LEN==32);
        CHECK(tx_dma[1]==(uint32_t)s_ep_in[0] && rx_dma[2]==(uint32_t)s_ep_out[1]);
        CHECK(registers.UEP2_RX_CTRL==USBHS_UEP_R_RES_ACK);
        CHECK(!(registers.UEP_TX_TOG_AUTO&1u) && !(registers.UEP_RX_TOG_AUTO&1u));
        gp_descriptors(0,device,config);
        CHECK(device[0]==18 && device[1]==1 && device[7]==64);
        CHECK(config[37]==0x81 && config[44]==2);
    }
    for(unsigned mode=MODE_PERF;mode<=MODE_PASSTHROUGH;mode++) {
        s_mode=(uint8_t)mode;s_arm_count=0;
        registers.UEP_TX_EN=7;registers.UEP_RX_EN=1;dev_hid_arm_endpoints();
        CHECK(registers.UEP_TX_EN==7 && registers.UEP_RX_EN==1);
    }
    printf("Gamepad actual endpoints: %u checks, %u failures\n",checks,failures);
    return failures?1:0;
}
'''
    args.output.mkdir(parents=True,exist_ok=True)
    source=(args.output/'gamepad_endpoints_actual.c').resolve()
    source.write_text(scaffold+'\n'+code+'\n'+tests,encoding='utf-8')
    env=dict(os.environ,TEMP=str(args.output.resolve()),TMP=str(args.output.resolve()))
    subprocess.run(['cl.exe','/nologo','/TC','/std:c11','/W3','/utf-8','/MT',
                    '/I'+str(root/'Janus/firmware/User'),
                    '/I'+str(root/'Janus/firmware/tests/stubs-lite'),
                    str(source),str(root/'Janus/firmware/User/gamepad.c'),
                    '/Fe:'+str(source.with_suffix('.exe')),'/Fo:'+str(args.output.resolve())+os.sep],check=True,env=env)
    raise SystemExit(subprocess.run([str(source.with_suffix('.exe'))]).returncode)


if __name__=='__main__':
    main()
