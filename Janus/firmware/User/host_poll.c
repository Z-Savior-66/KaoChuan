#include "host_hid.h"
#include "clone_source.h"
#include "hid_cadence.h"
#include "usb/usb_host_config.h"
#include <string.h>
static volatile uint32_t ticks;
static uint32_t last[CLONE_SOURCE_MAX][DEF_INTERFACE_NUM_MAX][4];
static uint8_t blocked[CLONE_SOURCE_MAX][DEF_INTERFACE_NUM_MAX];
void host_hid_poll_reset(void){ticks=0;memset(last,0,sizeof(last));memset(blocked,0,sizeof(blocked));}
void host_hid_poll_tick(void){ticks++;}
uint32_t host_hid_poll_period_us(uint8_t device,uint8_t iface,uint8_t ep)
{
    uint32_t period;clone_source_t *source=clone_source_edit(device);const uint8_t *desc;
    if(!source || iface>=DEF_INTERFACE_NUM_MAX || ep>=4u)return 0;
    period=hid_interval_us(source->speed,HostCtl[device].Interface[iface].InEndpInterval[ep]);
    if(HostCtl[device].Interface[iface].InEndpType[ep]==2u)period=1000u;
    desc=source->data.dev_desc;
    /* Confirmed customer receiver 046D:C54D: FS configuration advertises 10ms,
     * although its wireless input is 1kHz. USB 2.0 5.7.4 allows a shorter service
     * period, down to 1ms for FS. Scope the quirk to its primary mouse endpoint;
     * retain the raw descriptor and leave auxiliary/vendor endpoints unchanged. */
    if(source->speed==1u && desc[0]==18u && desc[8]==0x6Du && desc[9]==0x04u &&
       desc[10]==0x4Du && desc[11]==0xC5u && iface==0u &&
       HostCtl[device].Interface[iface].Type==DEC_MOUSE &&
       HostCtl[device].Interface[iface].InEndpAddr[ep]==1u &&
       HostCtl[device].Interface[iface].InEndpType[ep]==3u && period==10000u)period=1000u;
    return period?period:1000u;
}
uint8_t host_hid_poll_due(uint8_t device,uint8_t iface,uint8_t ep)
{
    uint32_t period=host_hid_poll_period_us(device,iface,ep),now=ticks,elapsed;
    if(!period)return 0;
    period=(period+124u)/125u;
    elapsed=now-last[device][iface][ep];if(elapsed<period)return 0;
    blocked[device][iface]&=(uint8_t)~(1u<<ep);
    last[device][iface][ep]=now-elapsed%period;return 1;
}

uint8_t host_hid_poll_blocked(uint8_t device,uint8_t iface,uint8_t ep)
{
    const uint32_t period=host_hid_poll_period_us(device,iface,ep);
    if(!period || (uint32_t)(ticks-last[device][iface][ep])<(period+124u)/125u)return 0;
    const uint8_t bit=(uint8_t)(1u<<ep);
    if(blocked[device][iface]&bit)return 0;
    blocked[device][iface]|=bit;
    return 1;
}
