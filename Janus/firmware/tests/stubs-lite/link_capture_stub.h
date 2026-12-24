/**
 * @file    link_capture_stub.h
 * @brief   链路对象 + 发帧捕获（test_dispatch.c 与 test_async_push.c 共用）
 *
 * 为什么做成"可被 .c include 的头"：这一小段要被两个测试二进制各自用一次
 * （dispatch 接缝测试、异步推送布局测试），而两边的**其余**依赖桩不同
 * （test_link_stub.c 还要桩掉 safety_*，而 safety 测试必须用真 safety.c）。
 * 头里全部是"每 TU 一份"的定义，一个二进制只 include 一次即可。
 *
 * ★★ 这里有一条**契约**，不要为了省事改掉：
 *   `link_serial_init()` / `link_eth_init()` 必须像真 link_serial.c /
 *   link_eth.c 那样**在 init 时才填充 g_link_uart2/3/eth**，而不是让测试
 *   提前填好。2026-10-15 审计的 P0 就是"link_init_all() 先拷贝后 init"
 *   （真机上 g_link[] 恒为空 → 网口连同 WCHNET_MainTask 全死、回读全死、
 *   串口日志全丢），而当时的桩恰好把真机顺序倒了过来，1022 项断言全绿。
 *   现在顺序一旦被改回去，测试会在 link_get() 处立刻 FATAL。
 */

#ifndef __LINK_CAPTURE_STUB_H__
#define __LINK_CAPTURE_STUB_H__

#include <stdio.h>
#include <string.h>

#include "link.h"
#include "proto.h"
#include "state.h"

/* ============================ 发帧捕获 ============================ */

#define CAP_MAX     64
#define CAP_LEN     PROTO_MAX_FRAME

static uint8_t  s_cap_buf[CAP_MAX][CAP_LEN];
static uint16_t s_cap_len[CAP_MAX];
static int      s_cap_n;

void stub_cap_reset(void)
{
    s_cap_n = 0;
}

int stub_cap_count(void)
{
    return s_cap_n;
}

/** 取第 i 个被捕获的帧（已解析），返回 1 成功 */
int stub_cap_get(int i, proto_frame_t *out)
{
    proto_rx_t rx;
    proto_frame_t f;

    if (i < 0 || i >= s_cap_n) { return 0; }
    memset(&rx, 0, sizeof(rx));
    if (proto_rx_feed(&rx, s_cap_buf[i], s_cap_len[i], &f) != 1) { return 0; }
    *out = f;
    return 1;
}

/** 取第 i 个被捕获帧的原始字节（用于校验线上长度这类判据） */
int stub_cap_raw(int i, const uint8_t **data, uint16_t *len)
{
    if (i < 0 || i >= s_cap_n) { return 0; }
    if (data) { *data = s_cap_buf[i]; }
    if (len)  { *len  = s_cap_len[i]; }
    return 1;
}

/** 统计命中某命令码的帧数 */
int stub_cap_count_cmd(uint8_t cmd)
{
    int i, n = 0;
    proto_frame_t f;
    for (i = 0; i < s_cap_n; i++)
    {
        if (stub_cap_get(i, &f) && f.cmd == cmd) { n++; }
    }
    return n;
}

/* ============================ 链路对象 ============================ */

static int stub_send(link_t *l, const uint8_t *data, uint16_t len)
{
    (void)l;
    /* 只捕获协议帧。
     * 真实链路上日志文本（"\r\n#..."）和二进制帧是混在一起走的，
     * 接收侧靠魔数 0xA5 同步。这里用同样的判据，
     * 这样测试捕获到的就只是协议帧，与真实上位机的视角一致。 */
    if (len == 0u || data[0] != PROTO_MAGIC0) { return 1; }
    if (s_cap_n >= CAP_MAX || len > CAP_LEN) { return 0; }
    memcpy(s_cap_buf[s_cap_n], data, len);
    s_cap_len[s_cap_n] = len;
    s_cap_n++;
    return 1;
}

static void stub_poll(link_t *l) { (void)l; }


/** 把三条链路都配好并挂上捕获器（等价于真 link_serial_init/link_eth_init 的填充） */
void stub_link_setup(void)
{
    memset(&g_link_uart2, 0, sizeof(g_link_uart2));
    memset(&g_link_uart3, 0, sizeof(g_link_uart3));
    memset(&g_link_eth,   0, sizeof(g_link_eth));

    g_link_uart2.id = LINK_UART2; g_link_uart2.name = "UART2";
    g_link_uart3.id = LINK_UART3; g_link_uart3.name = "UART3";
    g_link_eth.id   = LINK_ETH;   g_link_eth.name   = "ETH";

    g_link_uart2.enabled = g_link_uart2.up = 1u;
    g_link_uart3.enabled = g_link_uart3.up = 1u;
    g_link_eth.enabled   = g_link_eth.up   = 1u;

    g_link_uart2.send = stub_send; g_link_uart2.poll = stub_poll;
    g_link_uart3.send = stub_send; g_link_uart3.poll = stub_poll;
    g_link_eth.send   = stub_send; g_link_eth.poll   = stub_poll;

    stub_cap_reset();
}

/**
 * ★★ 关键：这两个桩必须**像真 link_serial.c / link_eth.c 那样在 init 时才填充对象**，
 * 而不是让测试提前填好 —— 否则 link_init_all() 里"先拷贝后 init"的顺序错误
 * 会被测试悄悄抹平（2026-10-15 审计实测：真机上 g_link[] 恒为空，
 * 网口连同 WCHNET_MainTask 一起全死，而 1022 项断言全绿）。
 * 现在只要顺序被改回去，任何一次 link_get() 都会拿到 NULL。
 */
void link_serial_init(void) { stub_link_setup(); }
void link_eth_init(void)    { }

#endif /* __LINK_CAPTURE_STUB_H__ */
