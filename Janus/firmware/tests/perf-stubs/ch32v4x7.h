#ifndef JANUS_PERF_STUB_H
#define JANUS_PERF_STUB_H
#include <stdint.h>
#if !defined(__riscv)
#define __attribute__(x)
#endif
typedef enum {DISABLE=0,ENABLE=1} FunctionalState;
#define RESET 0
typedef struct {uint32_t CNTLR,INTFR,enabled,interrupts;} TIM_TypeDef;
typedef struct {uint32_t CFGR0;} RCC_TypeDef;
typedef struct {uint32_t PCLK1_Frequency;} RCC_ClocksTypeDef;
typedef struct {uint32_t TIM_Period;uint16_t TIM_Prescaler,TIM_ClockDivision,TIM_CounterMode;} TIM_TimeBaseInitTypeDef;
extern TIM_TypeDef test_perf_timer;
extern RCC_TypeDef test_perf_rcc;
#define TIM6 (&test_perf_timer)
#define RCC (&test_perf_rcc)
#define TIM6_IRQn 70
#define RCC_PB1Periph_TIM6 16u
#define RCC_PPRE1 0x700u
#define RCC_PPRE1_DIV1 0u
#define TIM_IT_Update 1u
#define TIM_FLAG_Update 1u
#define TIM_CKD_DIV1 0u
#define TIM_CounterMode_Up 0u
void RCC_PB1PeriphClockCmd(uint32_t,FunctionalState);
void RCC_GetClocksFreq(RCC_ClocksTypeDef*);
void TIM_TimeBaseInit(TIM_TypeDef*,TIM_TimeBaseInitTypeDef*);
void TIM_Cmd(TIM_TypeDef*,FunctionalState);
void TIM_SetCounter(TIM_TypeDef*,uint16_t);
uint16_t TIM_GetCounter(TIM_TypeDef*);
int TIM_GetFlagStatus(TIM_TypeDef*,uint16_t);
void TIM_ClearITPendingBit(TIM_TypeDef*,uint16_t);
void TIM_ITConfig(TIM_TypeDef*,uint16_t,FunctionalState);
void NVIC_SetPriority(int,unsigned);
void NVIC_EnableIRQ(int);
#endif
