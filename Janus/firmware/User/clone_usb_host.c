/* Real-device control transactions execute only in the main-loop context. */
#include "host_hid.h"
#include "safety.h"
#include "clone_source.h"
#include "clone_usb_host.h"
#include "clone_host_ep0.h"
#include "usb/usb_host_config.h"
#include <string.h>
extern uint32_t USBHSH_ControlTimeout;
static uint16_t out_toggle[CLONE_SOURCE_MAX][16];
static uint32_t out_generation[CLONE_SOURCE_MAX];
uint8_t clone_usb_out(uint8_t device,uint8_t endpoint,uint8_t *data,uint16_t length)
{
    uint8_t slot,address=0,saved,result,iface,ep;uint16_t *toggle;clone_source_t *source=clone_source_edit(device);
    ROOT_HUB_DEVICE *root=&RootHubDev[DEF_USBHS_PORT_INDEX];
    if(!source || !source->ready || endpoint>15 || !endpoint || length>512)return ERR_USB_DISCON;
    if(root->DeviceIndex==device && root->bStatus>=ROOT_DEV_SUCCESS)address=root->bAddress;
    else for(slot=0;slot<root->bPortNum && slot<DEF_NEXT_HUB_PORT_NUM_MAX;slot++)
        if(root->Device[slot].DeviceIndex==device && root->Device[slot].bStatus>=ROOT_DEV_SUCCESS){address=root->Device[slot].bAddress;break;}
    if(!address)return ERR_USB_DISCON;
    if(out_generation[device]!=source->generation){memset(out_toggle[device],0,sizeof(out_toggle[device]));out_generation[device]=source->generation;}
    toggle=&out_toggle[device][endpoint];
    for(iface=0;iface<HostCtl[device].InterfaceNum && iface<DEF_INTERFACE_NUM_MAX;iface++)
      for(ep=0;ep<HostCtl[device].Interface[iface].OutEndpNum && ep<4;ep++)
        if(HostCtl[device].Interface[iface].OutEndpAddr[ep]==endpoint)toggle=&HostCtl[device].Interface[iface].OutEndpTog[ep];
    saved=USBHSH->DEV_ADDR;USBHSH_SetSelfAddr(address);
    result=USBHSH_SendEndpData(endpoint,toggle,data,length);
    USBHSH_SetSelfAddr(saved);return result;
}
uint8_t clone_usb_request(uint8_t device,const uint8_t setup[8],uint8_t *data,uint16_t *length)
{
    uint8_t slot,found=0,address=0,ep0=0,result,saved_address;
    uint32_t previous_timeout;
    uint16_t need=(uint16_t)(setup[6]|((uint16_t)setup[7]<<8));
    ROOT_HUB_DEVICE *root=&RootHubDev[DEF_USBHS_PORT_INDEX];
    if(!length || need>*length || (need && !data))return ERR_USB_UNSUPPORT;
    if(device==root->DeviceIndex && root->bStatus>=ROOT_DEV_CONNECTED){
        address=root->bAddress;ep0=root->bEp0MaxPks;found=1;
    } else for(slot=0;slot<root->bPortNum && slot<DEF_NEXT_HUB_PORT_NUM_MAX;slot++){
        if(root->Device[slot].DeviceIndex==device && root->Device[slot].bStatus>=ROOT_DEV_CONNECTED){
            address=root->Device[slot].bAddress;ep0=root->Device[slot].bEp0MaxPks;found=1;break;
        }
    }
    if(!found || !address || !ep0)return ERR_USB_DISCON;
    saved_address=USBHSH->DEV_ADDR;USBHSH_SetSelfAddr(address);
    memcpy(pUSBHS_SetupRequest,setup,8);safety_feed_watchdog();
    previous_timeout=USBHSH_ControlTimeout;USBHSH_ControlTimeout=150u;
    result=USBHSH_CtrlTransfer(ep0,data,length);USBHSH_ControlTimeout=previous_timeout;
    USBHSH_SetSelfAddr(saved_address);safety_feed_watchdog();return result;
}

extern uint8_t USBHSH_TransactOnce(uint8_t pid,uint16_t toggle);

static host_ep0_result_t ep0_token(void *context, host_ep0_stage_t stage, uint8_t in,
                                  uint8_t data1, uint8_t *data, uint16_t *length)
{
    const uint8_t address=*(const uint8_t *)context;
    const uint8_t saved=USBHSH->DEV_ADDR;
    const uint8_t pid=stage==HOST_EP0_SETUP ? USB_PID_SETUP : in ? USB_PID_IN : USB_PID_OUT;
    USBHSH_SetSelfAddr(address);
    USBHSH->TX_LEN=in ? 0 : *length;
    if (!in && *length) memcpy(USBHS_TX_Buf,data,*length);
    const uint8_t result=USBHSH_TransactOnce(pid,data1 ? USBHS_UH_T_TOG_DATA1 : 0);
    if (result==ERR_SUCCESS && in) {
        const uint16_t received=USBHSH->RX_LEN;
        if (received<=*length && received) memcpy(data,USBHS_RX_Buf,received);
        *length=received;
    }
    USBHSH_SetSelfAddr(saved);
    if (result==ERR_SUCCESS) return HOST_EP0_OK;
    if (result==(USB_PID_NAK|ERR_USB_TRANSFER)) return HOST_EP0_RETRY;
    return HOST_EP0_ERROR;
}

int clone_usb_step(uint8_t device,const uint8_t setup[8],uint8_t *data,uint16_t *length,uint32_t job)
{
    static clone_host_ep0_t transfer;
    ROOT_HUB_DEVICE *root=&RootHubDev[DEF_USBHS_PORT_INDEX];
    uint8_t address=0,packet_size=0;
    if (root->DeviceIndex==device && root->bStatus>=ROOT_DEV_SUCCESS) {
        address=root->bAddress;packet_size=root->bEp0MaxPks;
    } else {
        for (uint8_t i=0;i<root->bPortNum && i<DEF_NEXT_HUB_PORT_NUM_MAX;++i) {
            if (root->Device[i].DeviceIndex!=device || root->Device[i].bStatus<ROOT_DEV_SUCCESS) continue;
            address=root->Device[i].bAddress;packet_size=root->Device[i].bEp0MaxPks;
            break;
        }
    }
    if (!address) return ERR_USB_DISCON;
    return clone_host_ep0_step(&transfer,job,setup,data,length,packet_size,ep0_token,&address);
}

void clone_usb_reset_toggle(uint8_t device,uint8_t address)
{
    if (device>=CLONE_SOURCE_MAX) return;
    const uint8_t ep=(uint8_t)(address&15u);
    if (!(address&0x80u)) out_toggle[device][ep]=0;
    for (uint8_t i=0;i<HostCtl[device].InterfaceNum && i<DEF_INTERFACE_NUM_MAX;++i) {
        for (uint8_t j=0;j<4;++j) {
            if (address&0x80u) {
                if (j<HostCtl[device].Interface[i].InEndpNum && HostCtl[device].Interface[i].InEndpAddr[j]==ep)
                    HostCtl[device].Interface[i].InEndpTog[j]=0;
            } else if (j<HostCtl[device].Interface[i].OutEndpNum && HostCtl[device].Interface[i].OutEndpAddr[j]==ep) {
                HostCtl[device].Interface[i].OutEndpTog[j]=0;
            }
        }
    }
}
