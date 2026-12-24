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

_Static_assert(USBHS_UH_SPLIT_VALID==SPLIT_VALID,"SPLIT CONTROL layout");
_Static_assert(USBHS_UH_RX_NO_DATA==SPLIT_RX_NO_DATA,"SPLIT RX layout");
_Static_assert(USBHS_UH_RX_NO_RES==SPLIT_RX_NO_RES,"SPLIT RX handshake layout");
_Static_assert(USBHS_UH_TX_NO_DATA==SPLIT_TX_NO_DATA,"SPLIT TX layout");
_Static_assert(USBHS_UH_TX_NO_RES==SPLIT_TX_NO_RES,"SPLIT TX handshake layout");
static uint16_t microframe(void)
{
    /* RM: FRAME is the NEXT SOF's frame/microframe number. */
    uint32_t f=USBHSH->FRAME;
    return (uint16_t)((((f&0x7FFu)<<3)|((f>>16)&7u))-1u)&SPLIT_FRAME_MASK;
}
static uint8_t issue(const usb_split_command_t *c,uint8_t *data,uint16_t *length)
{
    uint32_t began,old_control,irq;uint8_t old_address,r,flags;
    uint16_t n;*length=0;
    if(!(USBHSH->PORT_STATUS&USBHS_UHIS_PORT_CONNECT))return SPLIT_DISCONNECT;
    old_address=USBHSH->DEV_ADDR;old_control=USBHSH->CONTROL;
    irq=irq_guard_enter();
    if(microframe()!=c->microframe){irq_guard_leave(irq);return SPLIT_IO_DEFER;}
    USBHSH->DEV_ADDR=c->address;
    USBHSH->SPLIT=c->split;
    /* Clear W1C completion BEFORE starting; a short HS packet can complete before
     * the next instruction, so clearing after HOST_ACTION would lose its event. */
    USBHSH->INT_FLAG=USBHS_UHIF_TRANSFER|USBHS_UHIF_TX_HALT|USBHS_UHIF_FIFO_OVER;
    USBHSH->CONTROL=c->control|USBHS_UH_HOST_ACTION;
    irq_guard_leave(irq);
    began=runtime_perf_now_us();
    while(!(USBHSH->INT_FLAG&USBHS_UHIF_TRANSFER)){
        if((uint32_t)(runtime_perf_now_us()-began)>=16u)break;
    }
    flags=USBHSH->INT_FLAG;
    r=(uint8_t)(USBHSH->INT_ST&USBHS_UH_R_TOKEN_MASK);
    USBHSH->CONTROL=0; /* Abort a timed-out action before releasing the DMA buffers. */
    if(!(flags&USBHS_UHIF_TRANSFER) || (flags&(USBHS_UHIF_TX_HALT|USBHS_UHIF_FIFO_OVER)))r=SPLIT_IO_ERROR;
    if(!(USBHSH->PORT_STATUS&USBHS_UHIS_PORT_CONNECT))r=SPLIT_DISCONNECT;
    if(data && (r==USB_PID_DATA0 || r==USB_PID_DATA1 || r==0x0Fu)){
        n=USBHSH->RX_LEN;
        if(n>SPLIT_PACKET_SIZE)r=SPLIT_IO_ERROR;
        else {if(data!=USBHS_RX_Buf)memcpy(data,USBHS_RX_Buf,n);*length=n;}
    }
    USBHSH->DEV_ADDR=old_address;
    USBHSH->CONTROL=old_control&~USBHS_UH_HOST_ACTION;
    return r;
}
static void idle(void){safety_feed_watchdog();link_poll_fast();Delay_Us(1);}
const usb_split_io_t host_split_io={microframe,runtime_perf_now_us,issue,idle};
