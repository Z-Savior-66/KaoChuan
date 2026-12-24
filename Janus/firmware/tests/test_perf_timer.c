/* Exercise the actual hardware timer backend, including pending IRQ races. */
#include "app_cfg.h"
#include "runtime_perf.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(x) do{if(!(x)){fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);exit(1);}}while(0)
TIM_TypeDef test_perf_timer;
RCC_TypeDef test_perf_rcc;
static uint32_t pclk,clock_mask;
static TIM_TimeBaseInitTypeDef configured;
static unsigned irq_priority,irq_enabled,roll_on_read;
void TIM6_IRQHandler(void);
void RCC_PB1PeriphClockCmd(uint32_t p,FunctionalState s){CHECK(s==ENABLE);clock_mask=p;}
void RCC_GetClocksFreq(RCC_ClocksTypeDef*c){c->PCLK1_Frequency=pclk;}
void TIM_TimeBaseInit(TIM_TypeDef*t,TIM_TimeBaseInitTypeDef*c){CHECK(t==TIM6);configured=*c;t->INTFR|=1;}
void TIM_Cmd(TIM_TypeDef*t,FunctionalState on){t->enabled=on;}
void TIM_SetCounter(TIM_TypeDef*t,uint16_t n){t->CNTLR=n;}
uint16_t TIM_GetCounter(TIM_TypeDef*t){if(roll_on_read){roll_on_read=0;t->INTFR|=1;t->CNTLR=2;}return (uint16_t)t->CNTLR;}
int TIM_GetFlagStatus(TIM_TypeDef*t,uint16_t f){return (t->INTFR&f)!=0;}
void TIM_ClearITPendingBit(TIM_TypeDef*t,uint16_t f){t->INTFR&=~f;}
void TIM_ITConfig(TIM_TypeDef*t,uint16_t f,FunctionalState on){CHECK(on==ENABLE);t->interrupts|=f;}
void NVIC_SetPriority(int irq,unsigned p){CHECK(irq==TIM6_IRQn);irq_priority=p;}
void NVIC_EnableIRQ(int irq){CHECK(irq==TIM6_IRQn);irq_enabled=1;}
int main(void)
{
    uint32_t words[RUNTIME_PERF_WORDS],before,after,us=0;unsigned i;
    pclk=100000000u;test_perf_rcc.CFGR0=0x400u;
    runtime_perf_init(200000000u);
    CHECK(clock_mask==RCC_PB1Periph_TIM6 && configured.TIM_Prescaler==199 && configured.TIM_Period==65535);
    CHECK(TIM6->enabled && TIM6->interrupts==1 && !TIM6->INTFR && irq_enabled && irq_priority==14);
    CHECK(runtime_perf_now()==0);
    TIM6->CNTLR=65535;before=runtime_perf_now();CHECK(before==65535u*200u);
    TIM6->CNTLR=0;TIM6->INTFR=1;after=runtime_perf_now();CHECK(after-before==200u);
    CHECK(!TIM6->INTFR);TIM6_IRQHandler();CHECK(runtime_perf_now()==after);
    TIM6->CNTLR=65535;before=runtime_perf_now();roll_on_read=1;after=runtime_perf_now();CHECK(after-before==600u);
    CHECK(!TIM6->INTFR);TIM6_IRQHandler();CHECK(runtime_perf_now()==after);
    TIM6->CNTLR=10;TIM6->INTFR=1;TIM6_IRQHandler();CHECK(runtime_perf_now()==(3u*65536u+10u)*200u);
    puts("PASS: pending overflow, overflow during counter read and delayed IRQ never move time backwards or count twice");
    runtime_perf_init(200000000u);before=0;
    for(i=0;i<400;i++){
        us+=65536u;TIM6->INTFR=1;TIM6->CNTLR=0;
        if(i&1)TIM6_IRQHandler();after=runtime_perf_now();CHECK(after-before==65536u*200u);before=after;
    }
    CHECK(after==us*200u);
    runtime_perf_poll(after);TIM6->CNTLR=17;runtime_perf_poll(runtime_perf_now());
    runtime_perf_fast(17u*200u,1);runtime_perf_snapshot(words);
    CHECK(words[0]==1 && words[1]==200000000u && words[9]==1 && words[10]==3400 && words[12]==3400);
    puts("PASS: 1us resolution preserves API clock units, including the 32-bit cycle-counter wrap");
    pclk=200000000u;test_perf_rcc.CFGR0=0;runtime_perf_init(200000000u);
    CHECK(configured.TIM_Prescaler==199 && !TIM6->CNTLR && !TIM6->INTFR && runtime_perf_now()==0);
    puts("PASS: timer clock accounts for APB prescaling; reinitialization clears epoch and pending IRQ");
    return 0;
}
