/**
 * @file    link_serial.c
 * @brief   串口链路：USART2（主控制）+ USART3（副链路/日志）
 *
 * 硬件依据（002 原理图）：
 *   USART2  TX=PA2(16) RX=PA3(17) CTS=PA0(14) RTS=PA1(15)   → CH346C 通道 A
 *   USART3  TX=PB10(42) RX=PB11(41) CTS=PB13(38) RTS=PB14(39) → CH346C 通道 B
 *   两路都接了 RTS/CTS 硬件流控。
 *
 * 性能设计（低延迟的关键）：
 *   · RX：DMA 循环缓冲，主循环独占消费；IDLE 中断仅清硬件标志。
 *     —— 6Mbps 下 RXNE 中断需要 60 万次/秒，会拖垮 USB HS 的实时性，
 *        所以必须走 DMA；IDLE 中断只在"一帧传完"时触发一次。
 *   · TX：整帧环形缓冲 + 分段 DMA；每段完成一次中断，保留硬件流控。
 *   · 硬件流控打开：高波特率下不会因为 MCU 忙而丢字节。
 *
 * ★ CH346 约束：两路波特率必须相同（>1M 时波特率不同会互斥，先打开的优先）。
 *   因此 link_serial_set_baud() 一次设置两路。
 */

#include "link.h"
#include "state.h"      /* state_now_ms() */
#include "dispatch.h"   /* dispatch_feed() */
#include "crit.h"
#include "dev_hid.h"
#include "runtime_perf.h"
#include <string.h>
#define SERIAL_RX_BUDGET 256u
#if LINK_RX_RING_SIZE<2 || LINK_RX_RING_SIZE>65535 || LINK_TX_RING_SIZE<2 || LINK_TX_RING_SIZE>65535
#error "Serial rings must fit a nonzero 16-bit DMA transfer count"
#endif
#if (LINK_RX_RING_SIZE & (LINK_RX_RING_SIZE-1u)) || (LINK_TX_RING_SIZE & (LINK_TX_RING_SIZE-1u))
#error "Serial ring sizes must be powers of two"
#endif

/* ============================ 私有结构 ============================ */

typedef struct
{
    USART_TypeDef       *uart;
    DMA_Channel_TypeDef *rx_dma;
    DMA_Channel_TypeDef *tx_dma;
    IRQn_Type            irqn;

    /* RX：DMA 循环缓冲 */
    __attribute__((aligned(4))) uint8_t rxbuf[LINK_RX_RING_SIZE];
    volatile uint32_t    rx_wraps;
    uint32_t            rx_consumed;
    volatile uint32_t    idle_at;
    volatile uint8_t     idle_pending,rx_fault;
    uint32_t            rx_tc,tx_tc,tx_te;

    /* TX：环形缓冲 + 单段 DMA；活动段完成前不释放空间 */
    __attribute__((aligned(4))) uint8_t txbuf[LINK_TX_RING_SIZE];
    volatile uint16_t    tx_head;
    volatile uint16_t    tx_tail;
    volatile uint16_t    tx_active;
    volatile uint8_t     tx_fault;
} serial_priv_t;

static serial_priv_t s_uart2;
static serial_priv_t s_uart3;

static uint32_t s_baud = UART_BAUD_DEFAULT;

/* Caller owns the short IRQ guard (or runs in the DMA ISR). Tail is held
 * until DMA completes, so new producers cannot overwrite in-flight bytes. */
static void tx_start(serial_priv_t *p)
{
    uint16_t n;
    if(p->tx_active || p->tx_fault || p->tx_head==p->tx_tail)return;
    n=p->tx_head>p->tx_tail?(uint16_t)(p->tx_head-p->tx_tail):(uint16_t)(LINK_TX_RING_SIZE-p->tx_tail);
    DMA_Cmd(p->tx_dma,DISABLE);
    DMA_ClearFlag(p->tx_tc|p->tx_te);
    p->tx_dma->MADDR=(uintptr_t)&p->txbuf[p->tx_tail];
    DMA_SetCurrDataCounter(p->tx_dma,n);p->tx_active=n;
    DMA_Cmd(p->tx_dma,ENABLE);
}

/* ============================ TX 环形缓冲 ============================ */

static uint16_t tx_free(const serial_priv_t *p)
{
    uint16_t head = p->tx_head;
    uint16_t tail = p->tx_tail;
    if (head >= tail)
    {
        return (uint16_t)(LINK_TX_RING_SIZE - (head - tail) - 1u);
    }
    return (uint16_t)(tail - head - 1u);
}

static int tx_push(serial_priv_t *p, const uint8_t *d, uint16_t n)
{
    uint16_t first;
    uint32_t irq_state;
    /* 主循环应答与 TIM4/TIM5 异步推送可能同时生产 TX 帧。
     * 整帧检查/入队必须原子完成，不能插入半帧或在容量不足时留下前缀。
     * WCH 的全局中断开关位于 CSR 0x800（与 core_riscv.h 一致）。 */
    irq_state=crit_enter();
    if (p->tx_fault || n > tx_free(p))
    {
        crit_exit(irq_state);
        return 0;
    }
    first=(uint16_t)(LINK_TX_RING_SIZE-p->tx_head);if(first>n)first=n;
    if(first)memcpy(p->txbuf+p->tx_head,d,first);
    if(n>first)memcpy(p->txbuf,d+first,n-first);
    p->tx_head=(uint16_t)((p->tx_head+n)&(LINK_TX_RING_SIZE-1u));
    tx_start(p);crit_exit(irq_state);
    return 1;
}

/** Complete one DMA chunk and arm the next; never send individual bytes here. */
static void tx_dma_isr(serial_priv_t *p,link_t *l)
{
    if(DMA_GetFlagStatus(p->tx_te)!=RESET){
        DMA_Cmd(p->tx_dma,DISABLE);DMA_ClearFlag(p->tx_tc|p->tx_te);
        p->tx_fault=1;p->tx_active=0;l->tx_drop++;return;
    }
    if(DMA_GetFlagStatus(p->tx_tc)!=RESET){
        DMA_Cmd(p->tx_dma,DISABLE);DMA_ClearFlag(p->tx_tc);
        p->tx_tail=(uint16_t)((p->tx_tail+p->tx_active)&(LINK_TX_RING_SIZE-1u));
        runtime_perf_tx(p->tx_active);p->tx_active=0;tx_start(p);
    }
}

static void rx_dma_isr(serial_priv_t *p)
{
    if(DMA_GetFlagStatus(p->rx_tc<<2)!=RESET){
        DMA_Cmd(p->rx_dma,DISABLE);DMA_ClearFlag(p->rx_tc|(p->rx_tc<<2));p->rx_fault=1;
    }else if(DMA_GetFlagStatus(p->rx_tc)!=RESET){
        DMA_ClearFlag(p->rx_tc);p->rx_wraps++;
    }
}

/* ============================ RX：IDLE 切帧 ============================ */

/** 把 DMA 已经搬进来的新字节喂给解析器 */
static uint32_t rx_produced(serial_priv_t *p)
{
    uint32_t produced,irq=crit_enter();uint16_t left;
    /* Claim a pending wrap here as well as in the ISR. An exact full-ring
     * burst must not look identical to an empty ring, nor be counted twice. */
    if(DMA_GetFlagStatus(p->rx_tc)!=RESET){DMA_ClearFlag(p->rx_tc);p->rx_wraps++;}
    left=DMA_GetCurrDataCounter(p->rx_dma);
    if(DMA_GetFlagStatus(p->rx_tc)!=RESET){
        DMA_ClearFlag(p->rx_tc);p->rx_wraps++;
        left=DMA_GetCurrDataCounter(p->rx_dma);
    }
    produced=p->rx_wraps*LINK_RX_RING_SIZE;
    if(left)produced+=LINK_RX_RING_SIZE-left;
    /* CNTR may be observed at zero before its circular reload. A claimed TC
     * already accounts for that full ring. Before TC becomes observable, wait
     * for the next poll instead of inventing a backwards/extra producer wrap. */
    else if((int32_t)(produced-p->rx_consumed)<0)produced=p->rx_consumed;
    crit_exit(irq);return produced;
}

static void rx_discard(serial_priv_t *p,link_t *l,uint32_t produced)
{
    runtime_perf_rx_loss(produced-p->rx_consumed);l->rx.len=0;l->rx.crc_err++;
    p->rx_consumed=produced;
    /* A lost release must never remain held while fresh commands keep the
     * idle guard alive. Physical input is preserved. */
    state_inj_panic();dev_hid_kick_output();
}

static void rx_drain(serial_priv_t *p, link_t *l)
{
    uint32_t produced,available;uint16_t n,offset,first;
    if(p->rx_fault){
        if(p->rx_fault==1){p->rx_fault=2;l->rx.len=0;l->rx.crc_err++;runtime_perf_rx_loss(0);state_inj_panic();dev_hid_kick_output();}
        return;
    }
    produced=rx_produced(p);available=produced-p->rx_consumed;
    if(available>LINK_RX_RING_SIZE){
        rx_discard(p,l,produced);return;
    }
    n=(uint16_t)(available>SERIAL_RX_BUDGET?SERIAL_RX_BUDGET:available);
    if(!n)return;
    offset=(uint16_t)(p->rx_consumed&(LINK_RX_RING_SIZE-1u));
    first=(uint16_t)(LINK_RX_RING_SIZE-offset);if(first>n)first=n;
    l->last_rx_ms=state_now_ms();l->rx_bytes+=n;
    /* Copy the bounded slice before command handling, so a slow command never
     * reads bytes that DMA has since overwritten underneath the parser. */
    {uint8_t data[SERIAL_RX_BUDGET];
     memcpy(data,p->rxbuf+offset,first);if(n>first)memcpy(data+first,p->rxbuf,n-first);
     produced=rx_produced(p);
     if(produced-p->rx_consumed>LINK_RX_RING_SIZE){rx_discard(p,l,produced);return;}
     p->rx_consumed+=n;dispatch_feed(l,data,n);}
}

/* ============================ 链路操作 ============================ */

static int uart_send(link_t *l, const uint8_t *data, uint16_t len)
{
    serial_priv_t *p = (serial_priv_t *)l->priv;

    if (!tx_push(p, data, len))
    {
        return 0;
    }
    return 1;
}

static void uart_poll(link_t *l)
{
    /* 唯一的 RX 消费者。ISR 与此处同时 rx_drain 会重复消费 DMA 数据，
     * 并在 CRC 检查/复制帧期间破坏解析器，甚至执行非预期命令。 */
    serial_priv_t *p = (serial_priv_t *)l->priv;
    // Error IRQs are deliberately masked: a held break or wrong-rate traffic
    // must not starve Ethernet/USB in an unbounded error interrupt storm.
    // Poll and discard the untrusted RX slice, then accept fresh frames.
    if (p->uart->STATR & (USART_FLAG_ORE | USART_FLAG_FE | USART_FLAG_NE | USART_FLAG_PE)) {
        (void)USART_ReceiveData(p->uart);
        rx_discard(p, l, rx_produced(p));
    }
    if(l->id==LINK_UART2)runtime_perf_poll(runtime_perf_now());
    {uint32_t irq=crit_enter(),at=p->idle_at;uint8_t pending=p->idle_pending;p->idle_pending=0;crit_exit(irq);
     if(pending)runtime_perf_idle(runtime_perf_now()-at);}
    rx_drain(p, l);
}

/* ============================ 中断服务 ============================ */

/** 两个串口共用的中断体 */
static void uart_isr(serial_priv_t *p, link_t *l)
{
    // Snapshot raw status once. Clear all RX error/IDLE flags with the required
    // STATR -> DATAR read sequence, even if an individual interrupt is masked.
    const uint32_t status = p->uart->STATR;
    if (status & USART_FLAG_IDLE)
    {
        if(!p->idle_pending){p->idle_at=runtime_perf_now();p->idle_pending=1;}
    }
    if (status & (USART_FLAG_IDLE | USART_FLAG_ORE | USART_FLAG_FE | USART_FLAG_NE | USART_FLAG_PE))
    {
        (void)USART_ReceiveData(p->uart);
        if (status & (USART_FLAG_ORE | USART_FLAG_FE | USART_FLAG_NE | USART_FLAG_PE))
            l->rx.crc_err++;
    }
}

#if CFG_ENABLE_UART_CTL
void UART_CTL_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void UART_CTL_IRQHandler(void)
{
    uart_isr(&s_uart2, &g_link_uart2);
}
void DMA1_Channel6_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void DMA1_Channel6_IRQHandler(void){rx_dma_isr(&s_uart2);}
void DMA1_Channel7_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void DMA1_Channel7_IRQHandler(void){tx_dma_isr(&s_uart2,&g_link_uart2);}
#endif

#if CFG_ENABLE_UART_AUX
void UART_AUX_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void UART_AUX_IRQHandler(void)
{
    uart_isr(&s_uart3, &g_link_uart3);
}
void DMA1_Channel3_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void DMA1_Channel3_IRQHandler(void){rx_dma_isr(&s_uart3);}
void DMA1_Channel2_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void DMA1_Channel2_IRQHandler(void){tx_dma_isr(&s_uart3,&g_link_uart3);}
#endif

/* ============================ 初始化 ============================ */

static void uart_hw_init(serial_priv_t *p, link_t *l,
                         USART_TypeDef *uart,
                         GPIO_TypeDef *tx_port, uint16_t tx_pin,
                         GPIO_TypeDef *rx_port, uint16_t rx_pin,
                         GPIO_TypeDef *cts_port, uint16_t cts_pin,
                         GPIO_TypeDef *rts_port, uint16_t rts_pin,
                         DMA_Channel_TypeDef *rx_dma, DMA_Channel_TypeDef *tx_dma,
                         IRQn_Type irqn,IRQn_Type rx_irq,IRQn_Type tx_irq,uint32_t rx_tc,uint32_t tx_tc,uint32_t tx_te)
{
    GPIO_InitTypeDef  gpio = {0};
    USART_InitTypeDef us = {0};
    DMA_InitTypeDef   dma = {0};

    p->uart   = uart;
    p->rx_dma = rx_dma;
    p->tx_dma = tx_dma;
    p->irqn   = irqn;
    p->rx_wraps=p->rx_consumed=0;p->rx_fault=p->tx_fault=p->idle_pending=0;
    p->rx_tc=rx_tc;p->tx_tc=tx_tc;p->tx_te=tx_te;p->tx_active=0;
    p->tx_head = 0u;
    p->tx_tail = 0u;

    l->priv = p;

    RCC_PB1PeriphClockCmd(RCC_PB1Periph_USART2 | RCC_PB1Periph_USART3, ENABLE);
    RCC_HBPeriphClockCmd(RCC_HBPeriph_DMA1, ENABLE);

    /* --- GPIO ---
     * TX / RTS  : 复用推挽
     * RX        : 上拉输入
     * CTS       : 上拉输入（低有效，空闲为高）  */
    gpio.GPIO_Speed = GPIO_Speed_High;

    gpio.GPIO_Mode  = GPIO_Mode_AF_PP;
    gpio.GPIO_Pin   = tx_pin;
    GPIO_Init(tx_port, &gpio);

    gpio.GPIO_Pin   = rts_pin;
    GPIO_Init(rts_port, &gpio);

    gpio.GPIO_Mode  = GPIO_Mode_IPU;
    gpio.GPIO_Pin   = rx_pin;
    GPIO_Init(rx_port, &gpio);

    gpio.GPIO_Pin   = cts_pin;
    GPIO_Init(cts_port, &gpio);

    /* --- USART：8N1 + 硬件流控（★ 必须开，高波特率下防丢字节） --- */
    us.USART_BaudRate            = s_baud;
    us.USART_WordLength          = USART_WordLength_8b;
    us.USART_StopBits            = USART_StopBits_1;
    us.USART_Parity              = USART_Parity_No;
    us.USART_HardwareFlowControl = USART_HardwareFlowControl_RTS_CTS;
    us.USART_Mode                = USART_Mode_Rx | USART_Mode_Tx;
    USART_Init(uart, &us);

    /* --- DMA：RX 循环，TX 单次 --- */
    DMA_DeInit(rx_dma);
    dma.DMA_PeripheralBaseAddr = (uintptr_t)(&uart->DATAR);
    dma.DMA_MemoryBaseAddr     = (uintptr_t)p->rxbuf;
    dma.DMA_DIR                = DMA_DIR_PeripheralSRC;
    dma.DMA_BufferSize         = LINK_RX_RING_SIZE;
    dma.DMA_PeripheralInc      = DMA_PeripheralInc_Disable;
    dma.DMA_MemoryInc          = DMA_MemoryInc_Enable;
    dma.DMA_PeripheralDataSize = DMA_PeripheralDataSize_Byte;
    dma.DMA_MemoryDataSize     = DMA_MemoryDataSize_Byte;
    dma.DMA_Mode               = DMA_Mode_Circular;      /* ★ 循环，永不停止 */
    dma.DMA_Priority           = DMA_Priority_VeryHigh;
    dma.DMA_M2M                = DMA_M2M_Disable;
    DMA_Init(rx_dma, &dma);
    DMA_ITConfig(rx_dma,DMA_IT_TC|DMA_IT_TE,ENABLE);
    DMA_Cmd(rx_dma, ENABLE);

    DMA_DeInit(tx_dma);
    dma.DMA_MemoryBaseAddr     = (uintptr_t)p->txbuf;
    dma.DMA_DIR                = DMA_DIR_PeripheralDST;
    dma.DMA_BufferSize         = LINK_TX_RING_SIZE;
    dma.DMA_Mode               = DMA_Mode_Normal;
    dma.DMA_Priority           = DMA_Priority_High;
    DMA_Init(tx_dma,&dma);DMA_ITConfig(tx_dma,DMA_IT_TC|DMA_IT_TE,ENABLE);

    USART_DMACmd(uart, USART_DMAReq_Rx|USART_DMAReq_Tx, ENABLE);
    NVIC_SetPriority(rx_irq,3u);NVIC_EnableIRQ(rx_irq);
    NVIC_SetPriority(tx_irq,3u);NVIC_EnableIRQ(tx_irq);

    /* --- 中断 --- */
    USART_ITConfig(uart, USART_IT_IDLE, ENABLE);
    USART_ITConfig(uart, USART_IT_ERR, DISABLE);
    USART_ITConfig(uart, USART_IT_PE, DISABLE);
    /* TXE 初始关闭，有数据要发时再开（避免空转中断） */
    USART_ITConfig(uart, USART_IT_TXE,  DISABLE);

    NVIC_SetPriority(irqn, 1u);     /* 高优先级：链路实时性优先于普通任务 */
    NVIC_EnableIRQ(irqn);

    USART_Cmd(uart, ENABLE);
}

void link_serial_init(void)
{
#if CFG_ENABLE_UART_CTL
    memset(&g_link_uart2, 0, sizeof(g_link_uart2));
    g_link_uart2.id      = LINK_UART2;
    g_link_uart2.name    = "UART2";
    g_link_uart2.enabled = 1u;
    g_link_uart2.up      = 1u;
    g_link_uart2.send    = uart_send;
    g_link_uart2.poll    = uart_poll;

    uart_hw_init(&s_uart2, &g_link_uart2, UART_CTL,
                 PIN_UART_CTL_TX_PORT, PIN_UART_CTL_TX,
                 PIN_UART_CTL_RX_PORT, PIN_UART_CTL_RX,
                 PIN_UART_CTL_CTS_PORT, PIN_UART_CTL_CTS,
                 PIN_UART_CTL_RTS_PORT, PIN_UART_CTL_RTS,
                 DMA1_Channel6, DMA1_Channel7, UART_CTL_IRQn,DMA1_Channel6_IRQn,DMA1_Channel7_IRQn,
                 DMA1_IT_TC6,DMA1_IT_TC7,DMA1_IT_TE7);
#endif

#if CFG_ENABLE_UART_AUX
    memset(&g_link_uart3, 0, sizeof(g_link_uart3));
    g_link_uart3.id      = LINK_UART3;
    g_link_uart3.name    = "UART3";
    g_link_uart3.enabled = 1u;
    g_link_uart3.up      = 1u;
    g_link_uart3.send    = uart_send;
    g_link_uart3.poll    = uart_poll;

    uart_hw_init(&s_uart3, &g_link_uart3, UART_AUX,
                 PIN_UART_AUX_TX_PORT, PIN_UART_AUX_TX,
                 PIN_UART_AUX_RX_PORT, PIN_UART_AUX_RX,
                 PIN_UART_AUX_CTS_PORT, PIN_UART_AUX_CTS,
                 PIN_UART_AUX_RTS_PORT, PIN_UART_AUX_RTS,
                 DMA1_Channel3, DMA1_Channel2, UART_AUX_IRQn,DMA1_Channel3_IRQn,DMA1_Channel2_IRQn,
                 DMA1_IT_TC3,DMA1_IT_TC2,DMA1_IT_TE2);
#endif
}

uint8_t link_serial_tx_idle(uint8_t link_id)
{
    serial_priv_t *p;
    uint8_t idle;
    uint32_t irq;
    if (link_id == LINK_UART2) p = &s_uart2;
    else if (link_id == LINK_UART3) p = &s_uart3;
    else return 1u;
    if (!p->uart) return 1u;
    irq = crit_enter();
    idle = (uint8_t)(!p->tx_active && p->tx_head == p->tx_tail &&
                     USART_GetFlagStatus(p->uart, USART_FLAG_TC) != RESET);
    crit_exit(irq);
    return idle;
}

static void uart_change_baud(serial_priv_t *p, link_t *l, uint32_t divisor)
{
    if (!p->uart) return;
    // Caller holds a short IRQ guard. Old-rate bytes must never be replayed
    // at the new rate, including logs queued on an unopened AUX port.
    USART_ITConfig(p->uart, USART_IT_IDLE, DISABLE);
    USART_ITConfig(p->uart, USART_IT_ERR, DISABLE);
    USART_DMACmd(p->uart, USART_DMAReq_Rx | USART_DMAReq_Tx, DISABLE);
    USART_Cmd(p->uart, DISABLE);
    DMA_Cmd(p->rx_dma, DISABLE);
    DMA_Cmd(p->tx_dma, DISABLE);
    DMA_ClearFlag(p->rx_tc | (p->rx_tc << 2) | p->tx_tc | p->tx_te);
    p->rx_wraps = p->rx_consumed = 0;
    p->tx_head = p->tx_tail = p->tx_active = 0;
    p->idle_pending = p->rx_fault = p->tx_fault = 0;
    l->rx.len = 0; // Keep diagnostics but discard any partial old-rate frame.
    p->rx_dma->MADDR = (uintptr_t)p->rxbuf;
    p->tx_dma->MADDR = (uintptr_t)p->txbuf;
    DMA_SetCurrDataCounter(p->rx_dma, LINK_RX_RING_SIZE);
    DMA_SetCurrDataCounter(p->tx_dma, 0);
    (void)p->uart->STATR;
    (void)USART_ReceiveData(p->uart);
    // Only BRR changes. Do not re-run full peripheral/clock setup with IRQs off.
    p->uart->BRR = divisor;
    DMA_Cmd(p->rx_dma, ENABLE);
    USART_Cmd(p->uart, ENABLE);
    USART_DMACmd(p->uart, USART_DMAReq_Rx | USART_DMAReq_Tx, ENABLE);
    USART_ITConfig(p->uart, USART_IT_IDLE, ENABLE);
    USART_ITConfig(p->uart, USART_IT_ERR, DISABLE);
    USART_ITConfig(p->uart, USART_IT_PE, DISABLE);
}

void link_serial_set_baud(uint32_t baud)
{
    RCC_ClocksTypeDef clocks;
    uint32_t irq, divisor;

    if (baud < UART_BAUD_MIN) { baud = UART_BAUD_MIN; }
    if (baud > UART_BAUD_MAX) { baud = UART_BAUD_MAX; }
    if (s_baud == baud) return;

    // Both UARTs use PCLK1. Calculate before masking interrupts; the register
    // encodes the integer PCLK/baud divisor, including its 1/16 fraction.
    RCC_GetClocksFreq(&clocks);
    divisor = (clocks.PCLK1_Frequency + baud / 2u) / baud;
    if (divisor < 16u || divisor > 65535u) return;

    irq = crit_enter();
#if CFG_ENABLE_UART_CTL
    uart_change_baud(&s_uart2, &g_link_uart2, divisor);
#endif
#if CFG_ENABLE_UART_AUX
    uart_change_baud(&s_uart3, &g_link_uart3, divisor);
#endif
    s_baud = baud;
    crit_exit(irq);
}

uint32_t link_serial_get_baud(void)
{
    return s_baud;
}
