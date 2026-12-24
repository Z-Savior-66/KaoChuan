#include "host_split.h"
#include "host_hid.h"
#include "clone_source.h"
#include "runtime_perf.h"
#include "irq_guard.h"
#include "link.h"
#include "safety.h"
#include "usb/usb_host_config.h"
#include "usb/ch32v407_usbhs_host.h"
#include <string.h>

extern const usb_split_io_t host_split_io;
extern uint32_t USBHSH_ControlTimeout;
static usb_split_t transfers;
static usb_split_route_t selected;
void host_split_init(void){usb_split_reset(&transfers);memset(&selected,0,sizeof(selected));}
void host_split_forget(uint8_t device){usb_split_forget(&transfers,device);}
void host_split_service(void){usb_split_service(&transfers,&host_split_io,1);}
void host_split_select(usb_split_route_t route){selected=route;}
usb_split_route_t host_split_route(void){return selected;}
uint8_t host_split_active(void){return selected.hub!=0u;}
usb_split_route_t host_split_child_route(uint8_t port,uint8_t slot)
{
    ROOT_HUB_DEVICE *root=&RootHubDev[port];usb_split_route_t route={0,0,0};
    if(slot<DEF_NEXT_HUB_PORT_NUM_MAX && root->bSpeed==USB_HIGH_SPEED &&
       root->Device[slot].bSpeed!=USB_HIGH_SPEED){
        route.hub=root->bAddress;route.port=(uint8_t)(slot+1u);route.speed=root->Device[slot].bSpeed;
    }
    return route;
}
void host_split_select_device(uint8_t port,uint8_t device)
{
    ROOT_HUB_DEVICE *root=&RootHubDev[port];uint8_t slot;usb_split_route_t route={0,0,0};
    if(device!=root->DeviceIndex && root->bType==USB_DEV_CLASS_HUB)
        for(slot=0;slot<root->bPortNum && slot<DEF_NEXT_HUB_PORT_NUM_MAX;slot++)
            if(root->Device[slot].DeviceIndex==device && root->Device[slot].bStatus>=ROOT_DEV_CONNECTED){
                route=host_split_child_route(port,slot);break;
            }
    selected=route;
}
uint8_t host_split_pending(uint8_t device,uint8_t iface,uint8_t ep)
{return usb_split_pending(&transfers,device,iface,ep);}
uint8_t host_split_read(uint8_t device,uint8_t iface,uint8_t ep,uint8_t *data,uint16_t *length,
    uint32_t *begin,uint32_t *end)
{
    uint8_t r;uint16_t *toggle=&HostCtl[device].Interface[iface].InEndpTog[ep];
    if(!usb_split_pending(&transfers,device,iface,ep))
        return usb_split_enqueue(&transfers,selected,device,iface,ep,USBHSH->DEV_ADDR,
            HostCtl[device].Interface[iface].InEndpAddr[ep],*toggle);
    r=usb_split_take(&transfers,device,iface,ep,data,length,toggle,begin,end);
    return r;
}
static uint8_t endpoint_type(uint8_t token)
{
    ROOT_HUB_DEVICE *root=&RootHubDev[DEF_USBHS_PORT_INDEX];uint8_t slot,d,i,e,ep=(uint8_t)(token>>4);
    if(!ep)return 0;
    for(slot=0;slot<root->bPortNum && slot<DEF_NEXT_HUB_PORT_NUM_MAX;slot++){
        if(root->Device[slot].bAddress!=USBHSH->DEV_ADDR)continue;
        d=root->Device[slot].DeviceIndex;if(d>=CLONE_SOURCE_MAX)break;
        for(i=0;i<HostCtl[d].InterfaceNum && i<DEF_INTERFACE_NUM_MAX;i++){
            if((token&15u)==USB_PID_IN){
                for(e=0;e<HostCtl[d].Interface[i].InEndpNum && e<4u;e++)
                    if(HostCtl[d].Interface[i].InEndpAddr[e]==ep)return HostCtl[d].Interface[i].InEndpType[e];
            }else{
                for(e=0;e<HostCtl[d].Interface[i].OutEndpNum && e<4u;e++)
                    if(HostCtl[d].Interface[i].OutEndpAddr[e]==ep)return HostCtl[d].Interface[i].OutEndpType[e];
            }
        }
    }
    return 0xFFu; /* Never guess a split transaction's endpoint type. */
}
static void clear_tt(usb_split_route_t route,uint8_t address,uint8_t token,uint8_t type)
{
    /* USB 2.0 11.24.2.3: discard a control/bulk transaction whose CSPLIT timed
     * out, so it cannot leave the TT holding an old SETUP forever. */
    uint8_t setup[8],saved_setup[8],saved_address=USBHSH->DEV_ADDR;uint16_t len=0,value;
    uint32_t old_timeout=USBHSH_ControlTimeout;
    usb_split_route_t saved=selected;const clone_source_t *root=clone_source_edit(RootHubDev[DEF_USBHS_PORT_INDEX].DeviceIndex);
    uint8_t tt_port=1u;uint16_t off;
    /* A multi-TT capable hub (device protocol 2) still defaults to its single-TT
     * alternate setting. Use the selected alt-0 interface's protocol. */
    if(root)for(off=0;off+2u<=root->data.cfg_len;){
        const uint8_t *p=root->data.cfg_desc+off;
        if(p[0]<2u || off+p[0]>root->data.cfg_len)break;
        if(p[1]==4u && p[0]>=9u && p[3]==0u && p[5]==9u && p[7]==2u){tt_port=route.port;break;}
        off=(uint16_t)(off+p[0]);
    }
    value=(uint16_t)((token>>4)|((uint16_t)address<<4)|((uint16_t)type<<11)|(((token&15u)==USB_PID_IN)?0x8000u:0u));
    setup[0]=0x23;setup[1]=8;setup[2]=(uint8_t)value;setup[3]=(uint8_t)(value>>8);
    setup[4]=tt_port;setup[5]=setup[6]=setup[7]=0;
    memcpy(saved_setup,pUSBHS_SetupRequest,8);memcpy(pUSBHS_SetupRequest,setup,8);
    memset(&selected,0,sizeof(selected));USBHSH_SetSelfAddr(route.hub);
    USBHSH_ControlTimeout=32u;
    (void)USBHSH_CtrlTransfer(RootHubDev[DEF_USBHS_PORT_INDEX].bEp0MaxPks,0,&len);
    USBHSH_ControlTimeout=old_timeout;
    USBHSH_SetSelfAddr(saved_address);selected=saved;memcpy(pUSBHS_SetupRequest,saved_setup,8);
}
uint8_t host_split_transact(uint8_t token,uint16_t toggle,uint32_t timeout)
{
    uint8_t r,clear=0,type=endpoint_type(token),address=USBHSH->DEV_ADDR;uint16_t length=0;
    uint32_t budget=timeout>1600u?200000u:timeout*125u;
    if(budget<2000u)budget=2000u;
    if((token&15u)==USB_PID_IN)toggle=(toggle&(0x80u|0x100u))?0x100u:0;
    else if((token&15u)==USB_PID_OUT)toggle=(toggle&(0x40u|0x100u))?0x100u:0;
    else toggle=0;
    r=usb_split_sync(&transfers,&host_split_io,selected,address,token,toggle,type,budget,timeout!=0u,USBHS_RX_Buf,&length,&clear);
    if(clear && r!=SPLIT_DISCONNECT)clear_tt(selected,address,token,type);
    USBHSH->CONTROL=toggle;return r;
}
