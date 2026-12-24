/* Bounds-checked endpoint capture, shared by root and hub HID enumeration. */
#include "host_hid.h"
#include "hid_clone.h"
#include "usb/usb_host_config.h"
#include <string.h>

uint8_t host_hid_device_class(uint8_t device_class, const uint8_t *config, uint16_t length)
{
    if (!config || length < 9 || config[0] != 9 || config[1] != 2) return DEF_DEV_TYPE_UNKNOWN;
    const uint16_t total = (uint16_t)(config[2] | ((uint16_t)config[3] << 8));
    if (total < 9 || total > length) return DEF_DEV_TYPE_UNKNOWN;
    uint8_t first_class = 0, has_hid = 0;
    for (uint16_t offset = 9; offset < total;) {
        const uint8_t *desc = config + offset;
        if (total - offset < 2 || desc[0] < 2 || desc[0] > total - offset) return DEF_DEV_TYPE_UNKNOWN;
        if (desc[1] == 4) {
            if (desc[0] < 9) return DEF_DEV_TYPE_UNKNOWN;
            if (desc[3] == 0) {
                if (!first_class) first_class = desc[5];
                if (desc[5] == USB_DEV_CLASS_HID) has_hid = 1;
            }
        }
        offset += desc[0];
    }
    if (device_class == USB_DEV_CLASS_HUB || device_class == USB_DEV_CLASS_STORAGE ||
        device_class == USB_DEV_CLASS_PRINTER || device_class == USB_DEV_CLASS_HID) return device_class;
    if (first_class == USB_DEV_CLASS_HUB || first_class == USB_DEV_CLASS_STORAGE ||
        first_class == USB_DEV_CLASS_PRINTER) return first_class;
    return has_hid ? USB_DEV_CLASS_HID : DEF_DEV_TYPE_UNKNOWN;
}

uint8_t host_hid_parse_config(uint8_t device,const uint8_t *data,uint16_t length)
{
    uint16_t offset=0,total;uint8_t iface=255,interface_class=0;
    if(device>=DEF_ONE_USB_SUP_DEV_TOTAL || !data || length<9 || data[0]!=9 || data[1]!=2)return ERR_USB_UNSUPPORT;
    total=(uint16_t)(data[2]|((uint16_t)data[3]<<8));
    if(total>length || total<9)return ERR_USB_UNSUPPORT;
    memset(&HostCtl[device],0,sizeof(HostCtl[device]));
    while(offset+2u<=total){
        uint8_t n=data[offset],type=data[offset+1];
        if(n<2 || (uint32_t)offset+n>total)goto fail;
        if(type==4){
            if(n<9 || data[offset+3]!=0 || HostCtl[device].InterfaceNum>=DEF_INTERFACE_NUM_MAX)goto fail;
            iface=HostCtl[device].InterfaceNum++;
            interface_class=data[offset+5];
            if(interface_class==USB_DEV_CLASS_HID){
                if(data[offset+7]==1)HostCtl[device].Interface[iface].Type=DEC_KEY;
                if(data[offset+7]==2)HostCtl[device].Interface[iface].Type=DEC_MOUSE;
            }
        }else if(type==0x21 && interface_class==USB_DEV_CLASS_HID){
            uint16_t report_length;
            if(iface==255 || n<9 || data[offset+6]!=0x22)goto fail;
            report_length=(uint16_t)(data[offset+7]|((uint16_t)data[offset+8]<<8));
            if(report_length>CLONE_REPORT_MAX)goto fail;
            HostCtl[device].Interface[iface].HidDescLen=report_length;
        }else if(type==5){
            uint8_t ep,attr,slot;uint16_t size;
            if(iface==255 || n<7)goto fail;
            ep=data[offset+2];attr=(uint8_t)(data[offset+3]&3);
            size=(uint16_t)(data[offset+4]|((uint16_t)data[offset+5]<<8));
            if(!(ep&15u) || (ep&0x70u) || !size || size>512 || (attr!=2 && attr!=3))goto fail;
            if(ep&0x80u){
                slot=HostCtl[device].Interface[iface].InEndpNum;if(slot>=4)goto fail;
                HostCtl[device].Interface[iface].InEndpAddr[slot]=(uint8_t)(ep&15u);
                HostCtl[device].Interface[iface].InEndpType[slot]=attr;
                HostCtl[device].Interface[iface].InEndpSize[slot]=size;
                HostCtl[device].Interface[iface].InEndpInterval[slot]=data[offset+6]?data[offset+6]:1;
                HostCtl[device].Interface[iface].InEndpNum++;
            }else{
                slot=HostCtl[device].Interface[iface].OutEndpNum;if(slot>=4)goto fail;
                HostCtl[device].Interface[iface].OutEndpAddr[slot]=(uint8_t)(ep&15u);
                HostCtl[device].Interface[iface].OutEndpType[slot]=attr;
                HostCtl[device].Interface[iface].OutEndpSize[slot]=size;
                HostCtl[device].Interface[iface].OutEndpNum++;
            }
        }
        offset=(uint16_t)(offset+n);
    }
    if(offset!=total || HostCtl[device].InterfaceNum!=data[4])goto fail;
    return ERR_SUCCESS;
fail:
    memset(&HostCtl[device],0,sizeof(HostCtl[device]));return ERR_USB_UNSUPPORT;
}
