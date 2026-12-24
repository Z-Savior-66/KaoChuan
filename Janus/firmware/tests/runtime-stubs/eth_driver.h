#ifndef JANUS_RUNTIME_STUB_ETH_H
#define JANUS_RUNTIME_STUB_ETH_H
#include "ch32v4x7.h"
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef struct _SOCK_INF SOCK_INF;
struct _SOCK_INF {
    u32 RecvStartPoint,RecvBufLen,DesPort,SourPort,ProtoType;
    u8 IPAddr[4];
    void (*AppCallBack)(SOCK_INF*,u32,u16,u8*,u32);
};
#define WCHNETTIMERPERIOD 10u
#define WCHNET_LIB_VER 0x1bu
#define WCHNET_ERR_SUCCESS 0u
#define WCHNET_MAX_SOCKET_NUM 1u
#define PROTO_TYPE_UDP 17u
#define GINT_STAT_UNREACH 1u
#define GINT_STAT_IP_CONFLI 2u
#define GINT_STAT_PHY_CHANGE 4u
#define GINT_STAT_SOCKET 8u
#define PHY_Linked_Status 1u
#define SINT_STAT_RECV 1u
#define SINT_STAT_TIM_OUT 2u
u8 WCHNET_GetVer(void);
void WCHNET_GetMacAddr(u8*);
u8 ETH_LibInit(u8*,u8*,u8*,u8*);
u8 WCHNET_SocketCreat(u8*,SOCK_INF*);
u8 WCHNET_SocketUdpSendTo(u8,u8*,u32*,u8*,u16);
void WCHNET_MainTask(void);
void WCHNET_TimeIsr(u16);
void WCHNET_ETHIsr(void);
u8 WCHNET_GetGlobalInt(void);
u8 WCHNET_GetPHYStatus(void);
u8 WCHNET_GetSocketInt(u16);
u8 WCHNET_QueryGlobalInt(void);
#endif
