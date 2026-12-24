"""Compile the actual generated USB init function against fake registers.

The stub endpoint/IRQ callbacks assert session state at publication time. No
hardware, UI, or copied implementation of the function under test is used.
Run in an MSVC developer environment, passing the generated vendor source.
"""
import argparse
import os
from pathlib import Path
import subprocess


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('source',type=Path)
    p.add_argument('output',type=Path)
    args=p.parse_args()
    text=args.source.read_text(encoding='utf-8')
    start=text.index('void USBHS_Device_Init(FunctionalState sta)')
    brace=text.index('{',start)
    depth=1; end=brace+1
    while depth:
        depth+=(text[end]=='{')-(text[end]=='}'); end+=1
    function=text[start:end]
    scaffold=r'''
#include <stdint.h>
#include <stdio.h>
typedef int FunctionalState;
enum {ENABLE=1,DISABLE=0,USBHS_IRQn=17};
enum {USBHS_UD_RST_LINK=1,USBHS_UD_RST_SIE=2,USBHS_UD_CLR_ALL=4,
      USBHS_UD_PHY_SUSPENDM=8,USBHS_UD_DMA_EN=16,USBHS_UD_DEV_EN=32,USBHS_UD_LPM_EN=128,
      USBHS_UDIE_BUS_RST=1,USBHS_UDIE_SUSPEND=2,USBHS_UDIE_BUS_SLEEP=4,
      USBHS_UDIE_LPM_ACT=8,USBHS_UDIE_TRANSFER=16,USBHS_UDIE_LINK_RDY=64};
static struct {uint8_t CONTROL,INT_EN,BASE_MODE,DEV_AD,INT_FG;} registers;
#define USBHSD (&registers)
static unsigned USBHS_DevConfig,USBHS_DevAddr,USBHS_DevSleepStatus,USBHS_DevEnumStatus,USBHS_SetupReqLen;
static unsigned failed,checks,irq_enabled,clock_enabled,endpoint_calls,desired_speed;
#define CHECK(c) do {checks++;if(!(c)){failed++;printf("FAIL line %d: %s\n",__LINE__,#c);}}while(0)
static void USBHS_RCC_Init(FunctionalState state){clock_enabled=state;}
static void NVIC_DisableIRQ(int irq){CHECK(irq==USBHS_IRQn);irq_enabled=0;}
static void NVIC_ClearPendingIRQ(int irq){CHECK(irq==USBHS_IRQn);CHECK(!irq_enabled);}
static uint8_t dev_hid_usb_speed_mode(void){return (uint8_t)desired_speed;}
static void USBHS_Device_Endp_Init(void){
    endpoint_calls++;
    CHECK(!irq_enabled);CHECK(clock_enabled);
    CHECK(!(USBHSD->CONTROL&(USBHS_UD_RST_SIE|USBHS_UD_CLR_ALL)));
    CHECK(!USBHS_DevConfig);CHECK(!USBHS_DevAddr);CHECK(!USBHS_DevSleepStatus);
    CHECK(!USBHS_DevEnumStatus);CHECK(!USBHS_SetupReqLen);CHECK(!USBHSD->DEV_AD);
}
static void NVIC_EnableIRQ(int irq){CHECK(irq==USBHS_IRQn);CHECK(endpoint_calls);irq_enabled=1;}
'''
    main_c=r'''
int main(void){
    for(unsigned i=0;i<4;i++){
        desired_speed=i&1;irq_enabled=1;endpoint_calls=0;clock_enabled=1;
        USBHS_DevConfig=1;USBHS_DevEnumStatus=1;USBHS_DevAddr=37;USBHSD->DEV_AD=37;
        USBHS_DevSleepStatus=3;USBHS_SetupReqLen=200;
        USBHS_Device_Init(DISABLE);
        CHECK(!irq_enabled);CHECK(clock_enabled);
        CHECK(!USBHS_DevConfig);CHECK(!USBHS_DevEnumStatus);CHECK(!USBHS_DevAddr);CHECK(!USBHSD->DEV_AD);
        USBHS_Device_Init(ENABLE);
        CHECK(irq_enabled);CHECK(endpoint_calls==1);CHECK(USBHSD->BASE_MODE==desired_speed);
        CHECK((USBHSD->CONTROL&(USBHS_UD_RST_SIE|USBHS_UD_RST_LINK|USBHS_UD_CLR_ALL))==0);
        CHECK(USBHSD->CONTROL&USBHS_UD_DEV_EN);
    }
    printf("USB session: %u checks, %u failures\n",checks,failed);
    return failed?1:0;
}
'''
    args.output.mkdir(parents=True,exist_ok=True)
    source=(args.output/'usb_session_actual.c').resolve()
    exe=(args.output/'usb_session_actual.exe').resolve()
    source.write_text(scaffold+'\n'+function+'\n'+main_c,encoding='utf-8')
    env=dict(os.environ,TEMP=str(args.output.resolve()),TMP=str(args.output.resolve()))
    subprocess.run(['cl.exe','/nologo','/TC','/std:c11','/W4','/utf-8','/MT',str(source),
                    '/Fe:'+str(exe),'/Fo:'+str(source.with_suffix('.obj'))],check=True,env=env)
    raise SystemExit(subprocess.run([str(exe)],check=False).returncode)


if __name__=='__main__':
    main()
