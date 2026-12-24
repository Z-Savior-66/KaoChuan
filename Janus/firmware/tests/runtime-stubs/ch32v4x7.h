#ifndef JANUS_RUNTIME_STUB_MCU_H
#define JANUS_RUNTIME_STUB_MCU_H
#include <stdint.h>
#include <stddef.h>
#if !defined(__riscv)
#define __attribute__(x)
#endif
typedef enum { DISABLE=0, ENABLE=1 } FunctionalState;
#define RESET 0
#define TIM2 ((void *)2)
#define TIM2_IRQn 44
#define ETH_IRQn 77
#define SystemCoreClock 200000000u
#define RCC_PB1Periph_TIM2 1u
#define TIM_IT_Update 1u
#define TIM_CKD_DIV1 0u
#define TIM_CounterMode_Up 0u
typedef struct { uint32_t TIM_Period; uint16_t TIM_Prescaler,TIM_ClockDivision,TIM_CounterMode; } TIM_TimeBaseInitTypeDef;
static inline void RCC_PB1PeriphClockCmd(uint32_t p,FunctionalState s){(void)p;(void)s;}
static inline void TIM_TimeBaseInit(void *p,TIM_TimeBaseInitTypeDef *s){(void)p;(void)s;}
static inline void TIM_ClearITPendingBit(void*p,uint32_t f){(void)p;(void)f;}
static inline void TIM_ITConfig(void*p,uint32_t f,FunctionalState s){(void)p;(void)f;(void)s;}
static inline void TIM_Cmd(void*p,FunctionalState s){(void)p;(void)s;}
static inline int TIM_GetITStatus(void*p,uint32_t f){(void)p;(void)f;return 0;}
void stub_irq_priority(int irq,unsigned priority);
static inline void NVIC_SetPriority(int irq,unsigned priority){stub_irq_priority(irq,priority);}
static inline void NVIC_EnableIRQ(int irq){(void)irq;}
#define IWDG_WriteAccess_Enable 1u
#define IWDG_Prescaler_64 64u
static inline void IWDG_WriteAccessCmd(unsigned x){(void)x;}
static inline void IWDG_SetPrescaler(unsigned x){(void)x;}
static inline void IWDG_SetReload(unsigned x){(void)x;}
static inline void IWDG_ReloadCounter(void){}
static inline void IWDG_Enable(void){}
static inline void NVIC_SystemReset(void){}
typedef enum {FLASH_BUSY=1,FLASH_ERROR=2,FLASH_COMPLETE=4} FLASH_Status;
void FLASH_Unlock(void);
void FLASH_Lock(void);
FLASH_Status FLASH_ErasePage(uint32_t address);
FLASH_Status FLASH_ProgramWord(uint32_t address,uint32_t word);
#endif
