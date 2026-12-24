/**
 * @file    link_eth.c
 * @brief   以太网链路：WCHNET UDP
 *
 * 硬件依据（002 原理图 + CH32V407 数据手册）：
 *   MCU 31~34 脚 MDIRN/MDIRP/MDITN/MDITP 经 100nF 隔直电容直连
 *   RJ45 一体化变压器座 HR911105A（J1）。
 *   **MAC + 10/100M PHY 全集成在 MCU 内部，外围只需电容**，
 *   因此这是 MCU 内部的最短路径，不存在 SPI 网卡芯片带来的额外延迟。
 *   网口指示灯由 MCU 的 PA4(ELED1 绿) / PA5(ELED2 黄) 驱动。
 *
 * ★ WCHNET 的两个硬性要求（漏掉任何一个协议栈都不会工作）：
 *   1. 必须有周期定时器调用 `WCHNET_TimeIsr(WCHNETTIMERPERIOD)`
 *      —— 负责 ARP 老化、重传、socket 状态机。本文件用 TIM2 实现。
 *   2. 主循环必须周期调用 `WCHNET_MainTask()`
 *      —— 由 link.h 的 link_poll_all() → eth_poll() 保证。
 *
 * 性能设计：
 *   · 单 UDP server socket，保留每个数据报的来源，使用有界队列
 *   · 回调返回后立即分发，网口栈仅在主循环运行
 *   · 不在收发路径上做任何阻塞等待
 */

#include "link.h"
#include "state.h"
#include "dispatch.h"
#include "safety.h"
#include "eth_driver.h"
#include "reset_trace.h"
#include "irq_guard.h"
#include <string.h>

/* ============================ 配置 ============================ */

static uint8_t  s_ip[4]   = NET_IP_DEFAULT;
static uint8_t  s_gw[4]   = NET_GW_DEFAULT;
static uint8_t  s_mask[4] = NET_MASK_DEFAULT;
static uint16_t s_port    = NET_PORT_DEFAULT;

static uint8_t  s_sock_id;
static uint8_t  s_up;
static uint8_t  s_have_peer;
static uint8_t  s_peer_ip[4];
static uint16_t s_peer_port;

#define ETH_RXBUF_LEN       1536u
#define ETH_UDP_PAYLOAD_MAX 512u
static __attribute__((aligned(4))) uint8_t s_socket_rxbuf[ETH_RXBUF_LEN];

#define ETH_QUEUE_LEN 8u
#define ETH_TX_QUEUE_LEN 32u
typedef struct
{
    uint16_t len, port;
    uint8_t ip[4];
    uint8_t data[ETH_UDP_PAYLOAD_MAX];
} eth_rx_packet_t;
typedef struct
{
    uint32_t queued_ms;
    uint16_t len, port;
    uint8_t ip[4];
    uint8_t data[PROTO_MAX_FRAME];
} eth_tx_packet_t;
static eth_rx_packet_t s_rx_queue[ETH_QUEUE_LEN];
static eth_tx_packet_t s_tx_queue[ETH_TX_QUEUE_LEN];
static uint8_t s_rx_head, s_rx_tail;
static volatile uint8_t s_tx_head, s_tx_tail;
static uint32_t s_rx_drops;

/* ============================ WCHNET 时间基准（TIM2） ============================ */

/**
 * WCHNET 需要一个固定周期的时基，回调 `WCHNET_TimeIsr(period_ms)`。
 *
 * 官方例程的做法（EVT/EXAM/ETH/UDPClient/User/main.c:54 + ch32v4x7_it.c:67）：
 *   PSC = WCHNETTIMERPERIOD * 1000 - 1
 *   ARR = SystemCoreClock / 1000000
 * 即"每 WCHNETTIMERPERIOD 毫秒中断一次"。
 * WCHNETTIMERPERIOD 由 vendor 的 net_config.h 定义（且要求 < 50）。
 *
 * 注意：这里**复用 TIM2** —— 本项目 TIM4 用于 1ms 节拍、TIM5 用于 HID 上报节拍，
 * 三者互不冲突。
 */
static void eth_timebase_init(void)
{
    TIM_TimeBaseInitTypeDef tb;

    RCC_PB1PeriphClockCmd(RCC_PB1Periph_TIM2, ENABLE);

    memset(&tb, 0, sizeof(tb));
    tb.TIM_Period        = SystemCoreClock / 1000000u;
    tb.TIM_Prescaler     = (uint16_t)(WCHNETTIMERPERIOD * 1000u - 1u);
    tb.TIM_ClockDivision = TIM_CKD_DIV1;
    tb.TIM_CounterMode   = TIM_CounterMode_Up;
    TIM_TimeBaseInit(TIM2, &tb);

    TIM_ClearITPendingBit(TIM2, TIM_IT_Update);
    TIM_ITConfig(TIM2, TIM_IT_Update, ENABLE);

    /* 低优先级：时基准确度要求不高，不能让协议栈计时抢掉 USB/串口的实时性 */
    NVIC_SetPriority(TIM2_IRQn, 12u);
    NVIC_EnableIRQ(TIM2_IRQn);

    TIM_Cmd(TIM2, ENABLE);
}

void TIM2_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void TIM2_IRQHandler(void)
{
    if (TIM_GetITStatus(TIM2, TIM_IT_Update) != RESET)
    {
        TIM_ClearITPendingBit(TIM2, TIM_IT_Update);
        /* ★ 必须调用：协议栈的全部内部计时依赖它 */
        WCHNET_TimeIsr(WCHNETTIMERPERIOD);
    }
}

/* ETH_Init() 会打开 ETH_IRQn。若应用没有提供此强符号，启动文件的弱
 * ETH_IRQHandler 会进入死循环：接入网线后 PHY/收包中断即触发 IWDG 复位。
 * 中断只交给官方驱动清状态、更新 PHY；协议收包与命令分发仍在主循环。 */
void ETH_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void ETH_IRQHandler(void)
{
    uint16_t previous = reset_trace_stage(0xE1u);
    WCHNET_ETHIsr();
    reset_trace_stage(previous);
}

static void eth_irq_set_priority(void)
{
    /* 官方 ETH_Init() 每次初始化都设为 0，包含改 IP 时的重新初始化。
     * 降到 UART(1)、HID TIM5(2) 之后，避免网口抢占输入转发。 */
    NVIC_SetPriority(ETH_IRQn, 8u);
}

/* ============================ 发送 ============================ */

static int eth_send(link_t *l, const uint8_t *data, uint16_t len)
{
    uint32_t irq_state;
    uint8_t next;
    eth_tx_packet_t *packet;
    (void)l;
    if (!s_up || !s_have_peer || len > PROTO_MAX_FRAME)
    {
        /* 还没收到过上位机的包，不知道往哪回（异步事件广播时会出现）。
         * 返回失败由上层计入 tx_drop，绝不阻塞。 */
        return 0;
    }

    /* TIM4/TIM5 也会发异步事件。不能在中断里重入主循环的 WCHNET 栈。
     * 只将完整帧和当时的对端一起入队，由 eth_poll 统一发送。 */
    irq_state = irq_guard_enter();
    next = (uint8_t)((s_tx_head + 1u) % ETH_TX_QUEUE_LEN);
    if (next == s_tx_tail)
    {
        irq_guard_leave(irq_state);
        return 0;
    }
    packet = &s_tx_queue[s_tx_head];
    packet->queued_ms = state_now_ms();
    packet->len = len;
    packet->port = s_peer_port;
    memcpy(packet->ip, s_peer_ip, 4u);
    memcpy(packet->data, data, len);
    s_tx_head = next;
    irq_guard_leave(irq_state);
    return 1;
}

static void eth_flush_tx(link_t *l)
{
    uint8_t budget = ETH_TX_QUEUE_LEN;
    while (s_tx_tail != s_tx_head && budget-- != 0u)
    {
        eth_tx_packet_t *packet = &s_tx_queue[s_tx_tail];
        u32 n = packet->len;
        if (WCHNET_SocketUdpSendTo(s_sock_id, packet->data, &n,
                                  packet->ip, packet->port) != WCHNET_ERR_SUCCESS)
        {
            /* MAC 只有两个 TX 描述符；突发查询不能因第三帧暂时忙就丢掉。
             * 返回主循环重试，100ms 后仍无法发出才丢弃，绝不阻塞 HID。 */
            if ((uint32_t)(state_now_ms() - packet->queued_ms) < 100u) { break; }
            l->tx_drop++;
        }
        s_tx_tail = (uint8_t)((s_tx_tail + 1u) % ETH_TX_QUEUE_LEN);
    }
}

/* ============================ 接收 ============================ */

/* 官方 UDPServer 接收回调：保留数据报来源，返回 WCHNET 后再分发命令。 */
static void eth_udp_received(SOCK_INF *socket, u32 ip, u16 port, u8 *data, u32 len)
{
    uint8_t i;
    uint8_t next = (uint8_t)((s_rx_head + 1u) % ETH_QUEUE_LEN);
    eth_rx_packet_t *packet;
    (void)socket;
    if (len > ETH_UDP_PAYLOAD_MAX || next == s_rx_tail)
    {
        s_rx_drops++;
        return;
    }
    packet = &s_rx_queue[s_rx_head];
    packet->len = (uint16_t)len;
    packet->port = port;
    for (i = 0u; i < 4u; i++) { packet->ip[i] = (uint8_t)(ip >> (i * 8u)); }
    memcpy(packet->data, data, len);
    s_rx_head = next;
}

static void eth_drain_rx(link_t *l)
{
    uint8_t budget=2u;
    while (s_rx_tail != s_rx_head && budget--)
    {
        eth_rx_packet_t *packet = &s_rx_queue[s_rx_tail];
        uint16_t len = packet->len;
        s_rx_tail = (uint8_t)((s_rx_tail + 1u) % ETH_QUEUE_LEN);
        /* 对端必须在处理第一条命令前建立，否则第一条应答会被丢掉。 */
        {
        uint32_t irq_state = irq_guard_enter();
        memcpy(s_peer_ip, packet->ip, 4u);
        s_peer_port = packet->port;
        s_have_peer = 1u;
        irq_guard_leave(irq_state);
        }
        l->last_rx_ms = state_now_ms();
        l->rx_bytes += len;
        link_poll_fast();
        dispatch_feed(l, packet->data, len);
        eth_flush_tx(l);
    }
}

/* ============================ 全局中断处理 ============================ */

/**
 * 把官方例程的 WCHNET_HandleGlobalInt 逻辑内联到本模块。
 * （官方例程里这个函数是"用户自己实现"的示例代码，不是库函数 ——
 *   所以这里必须自己写，不能去调一个不存在的库符号。）
 */
static void eth_handle_global_int(link_t *l)
{
    u8  intstat = WCHNET_GetGlobalInt();
    u16 i;

    if (intstat & GINT_STAT_UNREACH)
    {
        link_log("eth: unreach");
    }
    if (intstat & GINT_STAT_IP_CONFLI)
    {
        link_log("eth: ip conflict");
        dispatch_async_event(EVT_LINK_DOWN, LINK_ETH);
    }
    if (intstat & GINT_STAT_PHY_CHANGE)
    {
        u8 phy = WCHNET_GetPHYStatus();
        if (phy & PHY_Linked_Status)
        {
            link_log("eth: phy link up");
            dispatch_async_event(EVT_LINK_UP, LINK_ETH);
        }
        else
        {
            link_log("eth: phy link down");
            s_have_peer = 0u;       /* 断链后对端信息作废 */
            dispatch_async_event(EVT_LINK_DOWN, LINK_ETH);
        }
    }
    if (intstat & GINT_STAT_SOCKET)
    {
        for (i = 0; i < WCHNET_MAX_SOCKET_NUM; i++)
        {
            u8 si = WCHNET_GetSocketInt(i);
            if (si & SINT_STAT_RECV)
            {
                /* UDP server data and its source are supplied by AppCallBack. */
            }
            if (si & SINT_STAT_TIM_OUT)
            {
                s_have_peer = 0u;
            }
        }
    }
}

static void eth_poll(link_t *l)
{
    if (!s_up)
    {
        return;
    }

    /* WCHNET 主任务：协议栈状态机，必须周期调用 */
    reset_trace_stage(0x11u);
    WCHNET_MainTask();
    reset_trace_stage(0x12u);

    /* 有全局中断就处理 */
    if (WCHNET_QueryGlobalInt())
    {
        eth_handle_global_int(l);
    }

    /* WCHNET 回调已返回，命令中的改网参等操作不会重入协议栈。 */
    reset_trace_stage(0x13u);
    eth_drain_rx(l);
    eth_flush_tx(l);
}

/* ============================ socket 管理 ============================ */

static uint8_t eth_create_socket(void)
{
    SOCK_INF inf;

    memset(&inf, 0, sizeof(inf));
    /* UDP server：不指定远端 IP/端口，按官方 UDPServer 回调获取发送者。
     * 旧代码把远端地址填成本机 IP，实际命令无法进入接收路径。 */
    inf.SourPort   = s_port;            /* ★ 本机端口在这里设，没有单独的设端口 API */
    inf.ProtoType  = PROTO_TYPE_UDP;
    inf.RecvBufLen = ETH_RXBUF_LEN;
    inf.RecvStartPoint = (u32)s_socket_rxbuf;
    inf.AppCallBack = eth_udp_received;

    if (WCHNET_SocketCreat(&s_sock_id, &inf) != WCHNET_ERR_SUCCESS)
    {
        link_log("eth: socket create fail");
        return 0u;
    }
    return 1u;
}

/* ============================ 对外接口 ============================ */

static void eth_publish_up(uint8_t up)
{
    link_t *published=link_get(LINK_ETH);
    s_up=up;g_link_eth.up=up;
    if(published)published->up=up;
}

void link_eth_init(void)
{
    u8 mac[6];
    u8 r;

    memset(&g_link_eth, 0, sizeof(g_link_eth));
    g_link_eth.id      = LINK_ETH;
    g_link_eth.name    = "ETH";
    g_link_eth.enabled = 1u;
    g_link_eth.send    = eth_send;
    g_link_eth.poll    = eth_poll;

    /* 版本自检：库里版本与头文件不一致通常意味着拷错了 libwchnet.a */
    if (WCHNET_LIB_VER != WCHNET_GetVer())
    {
        link_log("eth: lib ver mismatch (%x vs %x)",
                 (unsigned)WCHNET_GetVer(), (unsigned)WCHNET_LIB_VER);
        safety_set_fault(0xE2u);
        eth_publish_up(0u);
        return;
    }

    WCHNET_GetMacAddr(mac);

    /* ★ 时基先起：ETH_LibInit 之后的内部计时依赖它 */
    eth_timebase_init();

    r = ETH_LibInit(s_ip, s_gw, s_mask, mac);
    eth_irq_set_priority();
    if (r != WCHNET_ERR_SUCCESS)
    {
        link_log("eth: init fail %02X", (unsigned)r);
        safety_set_fault(0xE3u);
        eth_publish_up(0u);
        return;
    }

    s_have_peer = 0u;
    s_rx_head = s_rx_tail = s_tx_head = s_tx_tail = 0u;
    eth_publish_up(eth_create_socket());

    link_log("eth up %u.%u.%u.%u:%u (lib %x)",
             s_ip[0], s_ip[1], s_ip[2], s_ip[3],
             (unsigned)s_port, (unsigned)WCHNET_GetVer());
}

void link_eth_reconfigure(const uint8_t ip[4], const uint8_t gw[4],
                          const uint8_t mask[4], uint16_t port)
{
    memcpy(s_ip, ip, 4);
    memcpy(s_gw, gw, 4);
    memcpy(s_mask, mask, 4);
    if (port != 0u) { s_port = port; }

    /* WCHNET 不支持热改 IP，必须重新初始化协议栈。
     * 重配期间停收停发，完成即恢复。 */
    eth_publish_up(0u);
    s_have_peer = 0u;
    s_rx_head = s_rx_tail = s_tx_head = s_tx_tail = 0u;

    {
        u8 mac[6];
        WCHNET_GetMacAddr(mac);
        u8 result = ETH_LibInit(s_ip, s_gw, s_mask, mac);
        eth_irq_set_priority();
        if (result == WCHNET_ERR_SUCCESS)
        {
            eth_publish_up(eth_create_socket());
            link_log("eth reconf %u.%u.%u.%u:%u",
                     ip[0], ip[1], ip[2], ip[3], (unsigned)s_port);
        }
        else
        {
            link_log("eth: reconf fail");
            safety_set_fault(0xE3u);
        }
    }
}

void link_eth_get_config(uint8_t ip[4], uint8_t gw[4], uint8_t mask[4], uint16_t *port)
{
    memcpy(ip, s_ip, 4);
    memcpy(gw, s_gw, 4);
    memcpy(mask, s_mask, 4);
    *port = s_port;
}

uint8_t link_eth_is_linked(void)
{
    if (!s_up) { return 0u; }
    return (uint8_t)((WCHNET_GetPHYStatus() & PHY_Linked_Status) ? 1u : 0u);
}
