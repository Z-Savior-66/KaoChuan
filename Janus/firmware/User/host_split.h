#ifndef JANUS_HOST_SPLIT_H
#define JANUS_HOST_SPLIT_H
#include "usb_split.h"
void host_split_init(void);
void host_split_forget(uint8_t device);
void host_split_service(void);
void host_split_select(usb_split_route_t route);
usb_split_route_t host_split_route(void);
usb_split_route_t host_split_child_route(uint8_t usb_port,uint8_t slot);
void host_split_select_device(uint8_t usb_port,uint8_t device);
uint8_t host_split_active(void);
uint8_t host_split_pending(uint8_t device,uint8_t iface,uint8_t ep);
uint8_t host_split_read(uint8_t device,uint8_t iface,uint8_t ep,uint8_t *data,uint16_t *length,
    uint32_t *begin_us,uint32_t *end_us);
/* Hook at USBHSH_Transact: every EP0 stage and non-HID OUT goes through the TT. */
uint8_t host_split_transact(uint8_t token,uint16_t toggle,uint32_t timeout);
#endif
