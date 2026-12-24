/* Host runtime tests: mock only the vendor I/O boundary, not Janus control flow. */
#ifndef JANUS_HOST_VENDOR_STUB_H
#define JANUS_HOST_VENDOR_STUB_H
#include <stdint.h>
#include "host_limits.h"
#define ENABLE 1
#define DEF_USBHS_PORT_INDEX 0
#define DEF_TOTAL_ROOT_HUB 1
#define DEF_INTERFACE_NUM_MAX JANUS_HOST_MAX_INTERFACES
#define DEF_ONE_USB_SUP_DEV_TOTAL 5
#define DEF_NEXT_HUB_PORT_NUM_MAX 4
#define ROOT_DEV_DISCONNECT 0
#define ROOT_DEV_CONNECTED 1
#define ROOT_DEV_FAILED 2
#define ROOT_DEV_SUCCESS 3
#define USB_LOW_SPEED 0
#define USB_FULL_SPEED 1
#define USB_HIGH_SPEED 2
#define USB_DEV_CLASS_HID 3
#define USB_DEV_CLASS_HUB 9
#define USB_DEV_CLASS_STORAGE 8
#define USB_DEV_CLASS_PRINTER 7
#define DEF_DEV_TYPE_UNKNOWN 0xFF
#define DEF_REP_DESCR_GETFAIL 0x48
#define DEC_KEY 1
#define DEC_MOUSE 2
#define ERR_SUCCESS 0x00
#define ERR_USB_DISCON 0x16
#define ERR_USB_TRANSFER 0x20
#define ERR_USB_UNSUPPORT 0xFB
#define ERR_USB_UNAVAILABLE 0xFC
#define ERR_USB_UNKNOWN 0xFE
#define DEF_DEV_DESCR_GETFAIL 0x45
#define USB_PID_STALL 0x0E
#define USB_PID_IN 0x09
#define USB_PID_OUT 0x01
#define USB_PID_SETUP 0x0D
#define USBHS_UH_FORCE_FS 0x40
#define HUB_PORT_RESET 4
#define HUB_C_PORT_CONNECTION 16
#define HUB_C_PORT_RESET 20
typedef struct {
    uint8_t bStatus, bType, bAddress, bSpeed, bEp0MaxPks, DeviceIndex;
} HUB_DEVICE;
typedef struct {
    uint8_t bStatus, bType, bAddress, bSpeed, bEp0MaxPks, DeviceIndex, bPortNum;
    HUB_DEVICE Device[4];
} ROOT_HUB_DEVICE;
typedef struct {
    uint8_t InterfaceNum;
    struct {
        uint8_t Type, InEndpNum, InEndpAddr[4], InEndpInterval[4], InEndpTimeCount[4];
        uint8_t InEndpType[4],OutEndpNum,OutEndpAddr[4],OutEndpType[4];
        uint16_t InEndpSize[4],OutEndpSize[4],OutEndpTog[4],HidDescLen;
        uint16_t InEndpTog[4];
        uint8_t SetReport_Flag;
    } Interface[DEF_INTERFACE_NUM_MAX];
} HOST_CTL;
typedef struct { uint8_t CFG,DEV_ADDR;uint32_t CONTROL,TX_LEN,RX_LEN; } host_registers_t;
extern host_registers_t test_usb_host;
#define USBHS2H (&test_usb_host)
extern ROOT_HUB_DEVICE RootHubDev[1];
extern HOST_CTL HostCtl[5];
extern uint8_t Com_Buf[512], DevDesc_Buf[18];
extern uint8_t test_usb_setup[8],USBHS_RX_Buf[512],USBHS_TX_Buf[512];
#define pUSBHS_SetupRequest test_usb_setup
extern uint32_t SystemCoreClock;
void TIM3_Init(uint16_t arr, uint16_t psc);
void USBHS_Host_Init(uint8_t enabled);
void USBH_MainDeal(void);
void USBHSH_SetSelfAddr(uint8_t address);
uint8_t USBHSH_CtrlTransfer(uint8_t ep0,uint8_t *data,uint16_t *length);
uint8_t USBHSH_SendEndpData(uint8_t endpoint,uint16_t *toggle,uint8_t *data,uint16_t length);
uint8_t USBHSH_CheckRootHubPortSpeed(void);
uint8_t USBH_EnumRootDevice(uint8_t port);
uint8_t USBH_EnumHubDevice(uint8_t port, uint8_t ep0);
uint8_t USBH_EnumHubPortDevice(uint8_t port, uint8_t slot, uint8_t *addr, uint8_t *type);
uint8_t USBH_EnumHidDevice(uint8_t port, uint8_t index, uint8_t ep0);
uint8_t HID_GetHidDesr(uint8_t port, uint8_t ep0, uint8_t iface, uint8_t *data, uint16_t *length);
uint8_t USBH_GetHidData(uint8_t port, uint8_t index, uint8_t intf, uint8_t endpoint,
                        uint8_t *buffer, uint16_t *length);
uint8_t HUB_GetPortStatus(uint8_t port, uint8_t ep0, uint8_t hub_port, uint8_t *buffer);
uint8_t HUB_ClearPortFeature(uint8_t port, uint8_t ep0, uint8_t hub_port, uint8_t feature);
uint8_t HUB_SetPortFeature(uint8_t port, uint8_t ep0, uint8_t hub_port, uint8_t feature);
uint8_t USBH_ClearEndpStall(uint8_t port, uint8_t endpoint);
void KB_AnalyzeKeyValue(uint8_t index, uint8_t intf, uint8_t *buffer, uint16_t length);
uint8_t KB_SetReport(uint8_t port, uint8_t index, uint8_t ep0, uint8_t intf);
void Delay_Ms(uint32_t ms);
#endif
