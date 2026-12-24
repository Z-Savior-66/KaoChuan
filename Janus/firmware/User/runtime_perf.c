#include "runtime_perf.h"
#include "irq_guard.h"
#if defined(__riscv) || defined(JANUS_PERF_TIMER_TEST)
#include "app_cfg.h"
#define PERF_TIMER_HZ 1000000u
static volatile uint32_t timer_high_us;
static uint32_t cycles_per_us;

static void timer_claim_wrap(void)
{
    if(TIM_GetFlagStatus(TIM6,TIM_FLAG_Update)!=RESET){
        TIM_ClearITPendingBit(TIM6,TIM_IT_Update);
        timer_high_us+=65536u;
    }
}

void TIM6_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void TIM6_IRQHandler(void)
{
    timer_claim_wrap();
}

uint32_t runtime_perf_now_us(void)
{
    uint32_t irq=irq_guard_enter(),low,now;
    /* Claim a pending overflow even inside a higher-priority UART/USB ISR.
     * Re-read after the counter to cover a wrap during the first read. */
    timer_claim_wrap();
    low=TIM_GetCounter(TIM6);
    if(TIM_GetFlagStatus(TIM6,TIM_FLAG_Update)!=RESET){
        timer_claim_wrap();low=TIM_GetCounter(TIM6);
    }
    now=timer_high_us+low;
    irq_guard_leave(irq);return now;
}
uint32_t runtime_perf_now(void){return runtime_perf_now_us()*cycles_per_us;}

static void timer_init(uint32_t clock_hz)
{
    RCC_ClocksTypeDef clk;
    TIM_TimeBaseInitTypeDef tb={0};
    uint32_t timer_hz;
    RCC_PB1PeriphClockCmd(RCC_PB1Periph_TIM6,ENABLE);
    TIM_Cmd(TIM6,DISABLE);
    RCC_GetClocksFreq(&clk);timer_hz=clk.PCLK1_Frequency;
    if((RCC->CFGR0&RCC_PPRE1)!=RCC_PPRE1_DIV1)timer_hz*=2u;
    tb.TIM_Prescaler=(uint16_t)(timer_hz/PERF_TIMER_HZ-1u);
    tb.TIM_Period=65535u;
    tb.TIM_ClockDivision=TIM_CKD_DIV1;tb.TIM_CounterMode=TIM_CounterMode_Up;
    TIM_TimeBaseInit(TIM6,&tb);TIM_SetCounter(TIM6,0u);
    timer_high_us=0u;cycles_per_us=clock_hz/PERF_TIMER_HZ;
    TIM_ClearITPendingBit(TIM6,TIM_IT_Update);
    TIM_ITConfig(TIM6,TIM_IT_Update,ENABLE);
    NVIC_SetPriority(TIM6_IRQn,14u);NVIC_EnableIRQ(TIM6_IRQn);
    TIM_Cmd(TIM6,ENABLE);
}
#else
uint32_t runtime_perf_now(void){return 0;}
uint32_t runtime_perf_now_us(void){return 0;}
#endif
static volatile uint32_t words[RUNTIME_PERF_WORDS];
uint32_t runtime_perf_clock_hz(void){return words[1];}
static uint32_t last_poll;
static uint8_t poll_valid;
void runtime_perf_init(uint32_t clock_hz)
{
    uint32_t irq=irq_guard_enter();unsigned i;
    for(i=0;i<RUNTIME_PERF_WORDS;i++)words[i]=0;
    words[0]=1;words[1]=clock_hz;poll_valid=0;irq_guard_leave(irq);
#if defined(__riscv) || defined(JANUS_PERF_TIMER_TEST)
    timer_init(clock_hz);
#endif
}
void runtime_perf_idle(uint32_t cycles)
{uint32_t irq=irq_guard_enter();words[2]++;if(cycles>words[3])words[3]=cycles;irq_guard_leave(irq);}
void runtime_perf_rx_loss(uint32_t bytes)
{uint32_t irq=irq_guard_enter();words[4]++;words[5]+=bytes;irq_guard_leave(irq);}
void runtime_perf_tx(uint32_t bytes)
{uint32_t irq=irq_guard_enter();words[6]++;words[7]+=bytes;irq_guard_leave(irq);}
void runtime_perf_fast(uint32_t cycles,uint8_t committed)
{uint32_t irq=irq_guard_enter();words[8]++;words[9]+=committed!=0;if(cycles>words[10])words[10]=cycles;irq_guard_leave(irq);}
void runtime_perf_poll(uint32_t now)
{
    uint32_t irq=irq_guard_enter(),gap=now-last_poll;
    if(poll_valid && gap>words[12])words[12]=gap;
    words[11]++;last_poll=now;poll_valid=1;irq_guard_leave(irq);
}
void runtime_perf_snapshot(uint32_t out[RUNTIME_PERF_WORDS])
{uint32_t irq=irq_guard_enter();unsigned i;for(i=0;i<RUNTIME_PERF_WORDS;i++)out[i]=words[i];irq_guard_leave(irq);}
