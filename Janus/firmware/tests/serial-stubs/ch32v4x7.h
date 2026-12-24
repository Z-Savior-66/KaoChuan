#ifndef JANUS_SERIAL_STUB_MCU_H
#define JANUS_SERIAL_STUB_MCU_H
#include "../runtime-stubs/ch32v4x7.h"
typedef int IRQn_Type;
typedef struct {uint32_t DATAR,STATR,BRR,flags,interrupts,dma,baud;} USART_TypeDef;
typedef struct {uint32_t PCLK1_Frequency;} RCC_ClocksTypeDef;
static inline void RCC_GetClocksFreq(RCC_ClocksTypeDef*c){c->PCLK1_Frequency=200000000;}
typedef struct {uint32_t CFGR,CNTR;uintptr_t MADDR,PADDR;} DMA_Channel_TypeDef;
typedef struct {uintptr_t DMA_PeripheralBaseAddr,DMA_MemoryBaseAddr;uint32_t DMA_DIR,DMA_BufferSize,DMA_PeripheralInc,DMA_MemoryInc,DMA_PeripheralDataSize,DMA_MemoryDataSize,DMA_Mode,DMA_Priority,DMA_M2M;} DMA_InitTypeDef;
typedef struct {uint32_t USART_BaudRate,USART_WordLength,USART_StopBits,USART_Parity,USART_HardwareFlowControl,USART_Mode;} USART_InitTypeDef;
typedef struct {int unused;} GPIO_TypeDef;
typedef struct {uint32_t GPIO_Speed,GPIO_Mode,GPIO_Pin;} GPIO_InitTypeDef;
extern USART_TypeDef test_uarts[2];extern DMA_Channel_TypeDef test_dma[8];
#define USART2 (&test_uarts[0])
#define USART3 (&test_uarts[1])
#define USART2_IRQn 54
#define USART3_IRQn 55
#define DMA1_Channel2 (&test_dma[2])
#define DMA1_Channel3 (&test_dma[3])
#define DMA1_Channel6 (&test_dma[6])
#define DMA1_Channel7 (&test_dma[7])
#define DMA1_Channel2_IRQn 28
#define DMA1_Channel3_IRQn 29
#define DMA1_Channel6_IRQn 32
#define DMA1_Channel7_IRQn 33
#define DMA_IT_TC 2u
#define DMA_IT_TE 8u
#define DMA1_IT_TC2 0x20u
#define DMA1_IT_TE2 0x80u
#define DMA1_IT_TC3 0x200u
#define DMA1_IT_TC6 0x200000u
#define DMA1_IT_TC7 0x2000000u
#define DMA1_IT_TE7 0x8000000u
#define GPIOA ((GPIO_TypeDef*)1)
#define GPIOB ((GPIO_TypeDef*)2)
#define GPIO_Pin_0 1u
#define GPIO_Pin_1 2u
#define GPIO_Pin_2 4u
#define GPIO_Pin_3 8u
#define GPIO_Pin_10 0x400u
#define GPIO_Pin_11 0x800u
#define GPIO_Pin_13 0x2000u
#define GPIO_Pin_14 0x4000u
#define GPIO_Mode_AF_PP 1u
#define GPIO_Mode_IPU 2u
#define GPIO_Speed_High 3u
#define RCC_PB1Periph_USART2 1u
#define RCC_PB1Periph_USART3 2u
#define RCC_HBPeriph_DMA1 1u
#define USART_WordLength_8b 0u
#define USART_StopBits_1 0u
#define USART_Parity_No 0u
#define USART_HardwareFlowControl_RTS_CTS 0x300u
#define USART_Mode_Rx 1u
#define USART_Mode_Tx 2u
#define USART_DMAReq_Rx 1u
#define USART_DMAReq_Tx 2u
#define USART_IT_IDLE 1u
#define USART_IT_ERR 2u
#define USART_IT_TXE 4u
#define USART_IT_ORE 8u
#define USART_IT_FE 16u
#define USART_IT_NE 32u
#define USART_IT_PE 64u
#define USART_FLAG_TC 128u
#define USART_FLAG_PE 1u
#define USART_FLAG_FE 2u
#define USART_FLAG_NE 4u
#define USART_FLAG_ORE 8u
#define USART_FLAG_IDLE 16u
#define DMA_DIR_PeripheralSRC 0u
#define DMA_DIR_PeripheralDST 1u
#define DMA_PeripheralInc_Disable 0u
#define DMA_MemoryInc_Enable 1u
#define DMA_PeripheralDataSize_Byte 1u
#define DMA_MemoryDataSize_Byte 1u
#define DMA_Mode_Circular 1u
#define DMA_Mode_Normal 0u
#define DMA_Priority_VeryHigh 3u
#define DMA_Priority_High 2u
#define DMA_M2M_Disable 0u
static inline void GPIO_Init(GPIO_TypeDef*p,GPIO_InitTypeDef*c){(void)p;(void)c;}
static inline void RCC_HBPeriphClockCmd(uint32_t p,FunctionalState s){(void)p;(void)s;}
static inline void USART_Init(USART_TypeDef*u,USART_InitTypeDef*c){u->baud=c->USART_BaudRate;u->BRR=(200000000u+c->USART_BaudRate/2)/c->USART_BaudRate;u->STATR|=USART_FLAG_TC;}
static inline uint16_t USART_ReceiveData(USART_TypeDef*u){u->STATR&=~(USART_FLAG_PE|USART_FLAG_FE|USART_FLAG_NE|USART_FLAG_ORE|USART_FLAG_IDLE);return (uint16_t)u->DATAR;}
static inline int USART_GetFlagStatus(USART_TypeDef*u,uint32_t bit){return (u->STATR&bit)!=0;}
static inline void USART_DMACmd(USART_TypeDef*u,uint32_t bits,FunctionalState s){if(s)u->dma|=bits;else u->dma&=~bits;}
static inline void USART_ITConfig(USART_TypeDef*u,uint32_t bits,FunctionalState s){if(s)u->interrupts|=bits;else u->interrupts&=~bits;}
static inline void USART_Cmd(USART_TypeDef*u,FunctionalState s){(void)u;(void)s;}
static inline int USART_GetITStatus(USART_TypeDef*u,uint32_t bit){return (u->flags&bit)!=0;}
void DMA_DeInit(DMA_Channel_TypeDef*);
void DMA_Init(DMA_Channel_TypeDef*,DMA_InitTypeDef*);
void DMA_Cmd(DMA_Channel_TypeDef*,FunctionalState);
void DMA_ITConfig(DMA_Channel_TypeDef*,uint32_t,FunctionalState);
void DMA_SetCurrDataCounter(DMA_Channel_TypeDef*,uint16_t);
uint16_t DMA_GetCurrDataCounter(DMA_Channel_TypeDef*);
int DMA_GetFlagStatus(uint32_t);
void DMA_ClearFlag(uint32_t);
#endif
