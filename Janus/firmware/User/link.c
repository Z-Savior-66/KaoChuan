/**
 * @file    link.c
 * @brief   链路公共实现：帧收发、广播、活跃链路判定
 */

#include "link.h"
#include <stdarg.h>
#include <stdio.h>   /* vsnprintf：日志格式化 */
#include <string.h>

link_t g_link[LINK_MAX];

#define LINK_NOW()      state_now_ms()

uint32_t state_now_ms(void);

/* ============================ 初始化 ============================ */

void link_init_all(void)
{
    /* ★★ 顺序是硬的：必须**先**让各链路模块把自己的对象填好
     *    （id/enabled/up/send/poll/priv 都在 link_*_init() 里写入），
     *    **再**按值拷进 g_link[]。
     *
     * 反过来写过的后果（2026-10-15 审计发现，实测复现）：
     *   g_link[] 里是三个 memset 过的空对象（enabled=0 / send=NULL），于是
     *     · link_poll_all() 一个链路都不轮询 → eth_poll() 永不执行
     *       → 夹在里面的 WCHNET_MainTask() 永不调用 → 网口收发双向全死；
     *     · link_broadcast() 对 g_link[] 发送时被 enabled==0 挡掉
     *       → ASYNC_BUTTON/ASYNC_KEY/ASYNC_EVENT 一条都发不出去（回读失效）；
     *     · link_log() 走 link_get(LINK_UART3) 恒 NULL → 串口日志全部丢弃。
     *   而串口收帧因为 ISR 直接用 &g_link_uart2 这个真对象，反而看起来是好的
     *   —— 这正是它难被发现的原因。
     *
     * 单元测试曾经测不到：tests/test_dispatch.c 先用 stub_link_setup() 把桩对象填好
     * 再调 link_init_all()，恰好把真机顺序倒了过来。
     * 现已改成"桩也在 init 时才填充对象"（tests/stubs-lite/test_link_stub.c），
     * 于是顺序一旦被改回去，test_dispatch 会在 link_get() 处立刻 FATAL。 */
    memset(g_link, 0, sizeof(g_link));

#if CFG_ENABLE_UART_CTL || CFG_ENABLE_UART_AUX
    link_serial_init();
#endif
#if CFG_ENABLE_ETH
    link_eth_init();
#endif

    g_link[0] = g_link_uart2;
    g_link[1] = g_link_uart3;
    g_link[2] = g_link_eth;
}

link_t *link_get(uint8_t id)
{
    uint8_t i;
    for (i = 0; i < LINK_MAX; i++)
    {
        if (g_link[i].id == id && g_link[i].enabled)
        {
            return &g_link[i];
        }
    }
    return NULL;
}

void link_poll_all(void)
{
    uint8_t i;
    for (i = 0; i < LINK_MAX; i++)
    {
        if (g_link[i].enabled && g_link[i].poll != NULL)
        {
            g_link[i].poll(&g_link[i]);
        }
    }
}

void link_poll_fast(void)
{
    uint8_t i;
    for(i=0;i<2u;i++)if(g_link[i].enabled && g_link[i].poll)g_link[i].poll(&g_link[i]);
}

/* ============================ 发送 ============================ */

uint8_t link_send_frame(link_t *l, uint8_t cmd, uint8_t seq, uint8_t ack_req,
                        const uint8_t *payload, uint8_t payload_len)
{
    uint8_t frame[PROTO_MAX_FRAME];
    uint16_t n;

    if (l == NULL || !l->enabled || !l->up || l->send == NULL)
    {
        return 0u;
    }

    n = proto_build(frame, cmd, seq, ack_req, payload, payload_len);
    if (n == 0u)
    {
        return 0u;
    }

    if (l->send(l, frame, n) == 0)
    {
        l->tx_drop++;
        return 0u;
    }
    l->tx_bytes += n;
    return 1u;
}

void link_broadcast(uint8_t cmd, uint8_t seq, const uint8_t *payload, uint8_t payload_len)
{
    uint8_t i;
    for (i = 0; i < LINK_MAX; i++)
    {
        (void)link_send_frame(&g_link[i], cmd, seq, 0u, payload, payload_len);
    }
}

/* ============================ 状态 ============================ */

uint8_t link_active_id(void)
{
    uint8_t  i;
    uint8_t  best = LINK_NONE;
    uint32_t best_ms = 0u;

    for (i = 0; i < LINK_MAX; i++)
    {
        if (!g_link[i].enabled) { continue; }
        if (g_link[i].rx_bytes == 0u) { continue; }     /* 从未收到过 */
        if (best == LINK_NONE || g_link[i].last_rx_ms > best_ms)
        {
            best = g_link[i].id;
            best_ms = g_link[i].last_rx_ms;
        }
    }
    return best;
}

uint32_t link_idle_ms(void)
{
    uint8_t  i;
    uint32_t best_idle = 0xFFFFFFFFu;
    uint32_t now = LINK_NOW();

    for (i = 0; i < LINK_MAX; i++)
    {
        if (!g_link[i].enabled) { continue; }
        if (g_link[i].rx_bytes == 0u)
        {
            continue;
        }
        {
            uint32_t idle = now - g_link[i].last_rx_ms;
            if (idle < best_idle) { best_idle = idle; }
        }
    }
    return (best_idle == 0xFFFFFFFFu) ? 0xFFFFFFFFu : best_idle;
}

const char *link_state_name(uint8_t id)
{
    switch (id)
    {
    case LINK_UART2: return "UART2";
    case LINK_UART3: return "UART3";
    case LINK_ETH:   return "ETH";
    default:         return "NONE";
    }
}

/* ============================ 日志 ============================ */

void link_log(const char *fmt, ...)
{
#if CFG_DEBUG_LOG
    char     buf[128];
    int      n;
    va_list  ap;
    uint16_t prefix = 3u;   /* "\r\n#" */

    buf[0] = '\r';
    buf[1] = '\n';
    buf[2] = '#';

    va_start(ap, fmt);
    n = vsnprintf(&buf[3], sizeof(buf) - 6u, fmt, ap);
    va_end(ap);

    if (n < 0) { n = 0; }
    if ((uint16_t)n > sizeof(buf) - 6u) { n = (int)(sizeof(buf) - 6u); }

    /* 以 "\r\n" 收尾，方便上位机按行切分 */
    buf[prefix + n]      = '\r';
    buf[prefix + n + 1u] = '\n';

    /* 走 UART_AUX；日志不参与协议解析（行首 '#' 与魔数 0xA5 5C 不冲突） */
    {
        link_t *aux = link_get(LINK_UART3);
        if (aux != NULL && aux->send != NULL)
        {
            (void)aux->send(aux, (const uint8_t *)buf, (uint16_t)(prefix + n + 2u));
        }
    }
#else
    (void)fmt;
#endif
}
