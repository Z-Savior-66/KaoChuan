/* Actual link_serial.c, with only DMA/UART registers and parser sink mocked. */
#include "link.h"
#include "runtime_perf.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define CHECK(x) do{if(!(x)){fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x);exit(1);}}while(0)
USART_TypeDef test_uarts[2];DMA_Channel_TypeDef test_dma[8];
link_t g_link[LINK_MAX];
static uint32_t flags;
static uint8_t captured[65536],wire[2][65536];
static unsigned captured_count,wire_count[2],panic_count,kicks,read_calls,overwrite_at;
static uint8_t fill[6000];
void DMA1_Channel2_IRQHandler(void);void DMA1_Channel3_IRQHandler(void);
void DMA1_Channel6_IRQHandler(void);void DMA1_Channel7_IRQHandler(void);
void USART2_IRQHandler(void);
void stub_irq_priority(int irq,unsigned priority){(void)irq;CHECK(priority==1 || priority==3);}
void DMA_DeInit(DMA_Channel_TypeDef*p){memset(p,0,sizeof(*p));}
void DMA_Init(DMA_Channel_TypeDef*p,DMA_InitTypeDef*c){p->MADDR=c->DMA_MemoryBaseAddr;p->PADDR=c->DMA_PeripheralBaseAddr;p->CNTR=c->DMA_BufferSize;}
void DMA_Cmd(DMA_Channel_TypeDef*p,FunctionalState on){if(on)p->CFGR|=1;else p->CFGR&=~1u;}
void DMA_ITConfig(DMA_Channel_TypeDef*p,uint32_t bits,FunctionalState on){(void)p;CHECK(on && bits==(DMA_IT_TC|DMA_IT_TE));}
void DMA_SetCurrDataCounter(DMA_Channel_TypeDef*p,uint16_t n){p->CNTR=n;}
int DMA_GetFlagStatus(uint32_t bit){return (flags&bit)!=0;}
void DMA_ClearFlag(uint32_t bit){flags&=~bit;}
static void receive(const uint8_t*data,unsigned n,int irq)
{
    unsigned i;DMA_Channel_TypeDef*p=DMA1_Channel6;
    for(i=0;i<n;i++){
        ((uint8_t*)p->MADDR)[LINK_RX_RING_SIZE-p->CNTR]=data[i];
        if(--p->CNTR==0){p->CNTR=LINK_RX_RING_SIZE;flags|=DMA1_IT_TC6;if(irq)DMA1_Channel6_IRQHandler();}
    }
}
uint16_t DMA_GetCurrDataCounter(DMA_Channel_TypeDef*p)
{
    if(p==DMA1_Channel6 && ++read_calls==overwrite_at)receive(fill,4096,0);
    return (uint16_t)p->CNTR;
}
uint32_t state_now_ms(void){return 1;}
void state_inj_panic(void){panic_count++;}
void dev_hid_kick_output(void){kicks++;}
uint16_t dispatch_feed(link_t*l,const uint8_t*data,uint16_t n)
{CHECK(l==&g_link_uart2 && n<=256 && captured_count+n<=sizeof(captured));memcpy(captured+captured_count,data,n);captured_count+=n;return n;}
static void reset(void)
{
    memset(g_link,0,sizeof(g_link));memset(test_dma,0,sizeof(test_dma));memset(test_uarts,0,sizeof(test_uarts));
    captured_count=wire_count[0]=wire_count[1]=panic_count=kicks=flags=read_calls=overwrite_at=0;
    runtime_perf_init(200000000u);link_serial_init();
    CHECK((USART2->dma&3)==3 && !(USART2->interrupts&USART_IT_TXE));
    CHECK((USART3->dma&3)==3 && !(USART3->interrupts&USART_IT_TXE));
    CHECK(!(USART2->interrupts&(USART_IT_ERR|USART_IT_PE)) && !(USART3->interrupts&(USART_IT_ERR|USART_IT_PE)));
}
static void poll(void){g_link_uart2.poll(&g_link_uart2);}
static void transmit(int which)
{
    DMA_Channel_TypeDef*p=which?DMA1_Channel2:DMA1_Channel7;
    CHECK(p->CFGR&1);CHECK(wire_count[which]+p->CNTR<=sizeof(wire[which]));
    memcpy(wire[which]+wire_count[which],(void*)p->MADDR,p->CNTR);wire_count[which]+=p->CNTR;p->CNTR=0;
    flags|=which?DMA1_IT_TC2:DMA1_IT_TC7;
    if(which)DMA1_Channel2_IRQHandler();else DMA1_Channel7_IRQHandler();
}
int main(void)
{
    unsigned i;uint32_t perf[RUNTIME_PERF_WORDS];
    for(i=0;i<sizeof(fill);i++)fill[i]=(uint8_t)(i*29u+7u);
    reset();receive(fill,4096,0);poll();CHECK(captured_count==256);
    DMA1_Channel6_IRQHandler();for(i=0;i<15;i++)poll();
    CHECK(captured_count==4096 && !memcmp(captured,fill,4096));poll();CHECK(captured_count==4096);
    runtime_perf_snapshot(perf);CHECK(!perf[4] && !panic_count);
    puts("PASS: an exact full RX ring is consumed once in bounded 256-byte slices, without a double wrap claim");
    reset();receive(fill,4096,1);DMA1_Channel6->CNTR=0;
    for(i=0;i<16;i++)poll();CHECK(captured_count==4096 && !memcmp(captured,fill,4096) && !panic_count);
    poll();CHECK(captured_count==4096);
    reset();receive(fill,4000,1);for(i=0;i<16;i++)poll();receive(fill+4000,96,0);
    flags&=~DMA1_IT_TC6;DMA1_Channel6->CNTR=0;poll();CHECK(captured_count==4000 && !panic_count);
    flags|=DMA1_IT_TC6;poll();CHECK(captured_count==4096 && !memcmp(captured,fill,4096) && !panic_count);
    puts("PASS: zero CNTR before/after TC publication neither fabricates a second ring nor underflows the producer distance");
    reset();receive(fill,4090,1);for(i=0;i<16;i++)poll();receive(fill+4090,30,1);poll();
    CHECK(captured_count==4120 && !memcmp(captured,fill,4120) && !panic_count);
    puts("PASS: IRQ-serviced RX wrap preserves the tail/head byte order");
    reset();receive(fill,5000,1);g_link_uart2.rx.len=4;poll();
    CHECK(captured_count==0 && panic_count==1 && kicks==1 && !g_link_uart2.rx.len);
    runtime_perf_snapshot(perf);CHECK(perf[4]==1 && perf[5]==5000);
    receive(fill,17,0);poll();CHECK(captured_count==17 && !memcmp(captured,fill,17));
    puts("PASS: overrun discards untrusted data, clears injected holds, preserves counters and recovers on fresh bytes");
    reset();receive(fill,100,0);overwrite_at=2;poll();CHECK(!captured_count && panic_count==1);
    puts("PASS: DMA overwrite during the bounded copy never reaches the parser");
    reset();
    CHECK(g_link_uart2.send(&g_link_uart2,fill,100));
    CHECK(g_link_uart2.send(&g_link_uart2,fill+100,1800));
    CHECK(!g_link_uart2.send(&g_link_uart2,fill,200));
    transmit(0);transmit(0);CHECK(wire_count[0]==1900 && !memcmp(wire[0],fill,1900));
    CHECK(g_link_uart2.send(&g_link_uart2,fill,500));
    CHECK(g_link_uart2.send(&g_link_uart2,fill+500,100));
    while(DMA1_Channel7->CFGR&1)transmit(0);
    CHECK(wire_count[0]==2500 && !memcmp(wire[0]+1900,fill,600));
    runtime_perf_snapshot(perf);CHECK(perf[7]==2500 && perf[6]>=4);
    puts("PASS: active TX bytes remain owned by DMA; full-frame rejection and ring-wrap chunks preserve wire order");
    reset();CHECK(g_link_uart2.send(&g_link_uart2,fill,7));
    flags|=DMA1_IT_TE7;DMA1_Channel7_IRQHandler();
    CHECK(!(DMA1_Channel7->CFGR&1) && g_link_uart2.tx_drop==1 && !g_link_uart2.send(&g_link_uart2,fill,7));
    CHECK(g_link_uart3.send(&g_link_uart3,fill,7));transmit(1);CHECK(wire_count[1]==7);
    flags|=DMA1_IT_TC6<<2;DMA1_Channel6_IRQHandler();poll();poll();CHECK(panic_count==1);
    puts("PASS: TX DMA error stops the failed channel; AUX remains usable; RX DMA error releases injection once");
    reset();
    CHECK(link_serial_tx_idle(LINK_UART2));
    CHECK(g_link_uart2.send(&g_link_uart2,fill,8));
    CHECK(!link_serial_tx_idle(LINK_UART2));
    transmit(0);USART2->STATR&=~USART_FLAG_TC;
    CHECK(!link_serial_tx_idle(LINK_UART2)); // DMA done is earlier than the last stop bit.
    USART2->STATR|=USART_FLAG_TC;CHECK(link_serial_tx_idle(LINK_UART2));
    CHECK(g_link_uart3.send(&g_link_uart3,fill,100)); // Closed AUX blocks its logs forever.
    CHECK(link_serial_tx_idle(LINK_UART2) && !link_serial_tx_idle(LINK_UART3));
    receive(fill,80,0);g_link_uart2.rx.len=9;g_link_uart3.rx.len=7;
    g_link_uart2.rx.crc_err=19;
    link_serial_set_baud(921600);
    CHECK(USART2->BRR==217 && USART3->BRR==217 && link_serial_get_baud()==921600);
    CHECK(!(DMA1_Channel2->CFGR&1) && !(DMA1_Channel7->CFGR&1));
    CHECK((DMA1_Channel3->CFGR&1) && (DMA1_Channel6->CFGR&1));
    CHECK(!g_link_uart2.rx.len && !g_link_uart3.rx.len && g_link_uart2.rx.crc_err==19);
    poll();CHECK(!captured_count);receive(fill,17,0);poll();
    CHECK(captured_count==17 && !memcmp(captured,fill,17));
    CHECK(g_link_uart3.send(&g_link_uart3,fill+100,13));transmit(1);
    CHECK(wire_count[1]==13 && !memcmp(wire[1],fill+100,13));
    CHECK(g_link_uart2.send(&g_link_uart2,fill,8));link_serial_set_baud(921600);
    CHECK(DMA1_Channel7->CFGR&1);transmit(0); // Same rate never discards queued traffic.
    puts("PASS: physical TC is required; both baud rates change together, stale DMA/parser state is dropped, same-rate traffic survives");
    reset();
    receive(fill,80,0);USART2->STATR|=USART_FLAG_FE|USART_FLAG_ORE;
    poll();CHECK(!captured_count && panic_count==1);
    CHECK(!(USART2->STATR&(USART_FLAG_FE|USART_FLAG_ORE)));
    receive(fill,17,0);poll();CHECK(captured_count==17);
    USART2->STATR|=USART_FLAG_IDLE|USART_FLAG_NE|USART_FLAG_PE;
    USART2_IRQHandler();CHECK(!(USART2->STATR&(USART_FLAG_IDLE|USART_FLAG_NE|USART_FLAG_PE)));
    link_serial_set_baud(12500000);
    CHECK(USART2->BRR==16 && USART3->BRR==16 && link_serial_get_baud()==12500000);
    CHECK(!(USART2->interrupts&(USART_IT_ERR|USART_IT_PE)));
    receive(fill,23,0);poll();CHECK(captured_count==40);
    link_serial_set_baud(6000000);CHECK(USART2->BRR==33 && USART3->BRR==33);
    receive(fill,11,0);poll();CHECK(captured_count==51);
    puts("PASS: RX error IRQs stay masked, errors are cleared/discarded by polling; 6M to 12.5M and back keep fresh DMA traffic usable");
    runtime_perf_init(200000000);runtime_perf_idle(100);runtime_perf_idle(20);runtime_perf_poll(0xfffffff0u);runtime_perf_poll(16);
    runtime_perf_fast(70,1);runtime_perf_snapshot(perf);
    CHECK(perf[0]==1 && perf[1]==200000000 && perf[2]==2 && perf[3]==100 && perf[12]==32 && perf[9]==1);
    puts("PASS: timing snapshots use explicit cycles and handle a 32-bit cycle-counter wrap");
    return 0;
}
