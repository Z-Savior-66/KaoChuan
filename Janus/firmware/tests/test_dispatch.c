/**
 * @file    test_dispatch.c
 * @brief   dispatch.c 与 link.c 的单元测试
 *
 * 验证的是**协议层与架构契约的接缝**：
 *   · 双协议（串口/网口）同帧格式、行为必须是字节级一致
 *   · 默认 ACK-free；只有 SEQ.bit7 置位才回包
 *   · 未知命令 → NAK(UNSUPPORTED)；CRC 错 → 不执行也不回包
 *   · 每条命令 → state 的映射正确（含 R1/R2 端到端）
 *   · ★ 断连保护「只停注入、不停透传」—— 架构契约
 *   · ★ MOVE_BATCH 逐段回放而不是求和 —— 架构要求（保落点复现）
 *
 * 编译：见 tests/run.sh
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "proto.h"
#include "state.h"
#include "link.h"
#include "dispatch.h"
#include "dev_hid.h"
#include "runtime_perf.h"

/* ---- 桩提供的接口 ---- */
void stub_link_setup(void);
void stub_cap_reset(void);
int  stub_cap_count(void);
int  stub_cap_get(int i, proto_frame_t *out);
int  stub_cap_count(void);
int  stub_cap_count_cmd(uint8_t cmd);
uint8_t  test_inject_allowed(void);
uint16_t test_inject_timeout(void);
uint8_t  test_sub_async(void);
void     stub_set_fault(uint8_t code);
uint8_t  stub_mode_set_calls(void);
uint8_t  stub_clone_cleared(void);
uint8_t  stub_reconnect_calls(void);
void     stub_reconnect_reset(void);
uint8_t  stub_build_clone_calls(void);
uint8_t  stub_build_clone_result(void);
void     stub_build_clone_reset(void);
void     stub_mode_reset(void);
void stub_network_reset(void);
unsigned stub_network_calls(void);
unsigned stub_network_saves(void);
uint16_t stub_network_saved_port(void);
void stub_serial_reset(void);
void stub_serial_ready(uint8_t id,uint8_t ready);
uint32_t stub_serial_baud(void);
uint32_t stub_serial_saved_baud(void);
unsigned stub_serial_calls(void);
uint8_t stub_serial_source(void);

static int g_pass, g_fail;

#define CHECK(cond) do {                                                    \
        if (cond) { g_pass++; }                                             \
        else { g_fail++; printf("    \033[31mFAIL\033[0m %d: %s\n",         \
                                __LINE__, #cond); }                          \
    } while (0)

#define CHECK_EQ(a, b) do {                                                 \
        long _a = (long)(a), _b = (long)(b);                                \
        if (_a == _b) { g_pass++; }                                         \
        else { g_fail++; printf("    \033[31mFAIL\033[0m %d: %s=%ld 期望 %ld\n",\
                                __LINE__, #a, _a, _b); }                      \
    } while (0)

/* ============================ 辅助 ============================ */

static state_out_t g_out;

static void pump(void)
{
    memset(&g_out, 0, sizeof(g_out));
    state_take_output(&g_out, state_now_ms());
}

/** 把一帧喂给指定链路 */
static void feed(link_t *l, uint8_t cmd, uint8_t seq, uint8_t ack,
                 const uint8_t *pl, uint8_t n)
{
    uint8_t frame[PROTO_MAX_FRAME];
    uint16_t len = proto_build(frame, cmd, seq, ack, pl, n);
    dispatch_feed(l, frame, len);
}

static uint16_t u16(const uint8_t *p) { return proto_get_u16(p); }

/** 整套重置：state + dispatch + 链路桩 */
static link_t *L2, *L3, *LE;

/** 取**最后一帧**指定命令的响应。
 *  ★ 为什么不能只取第 0 帧：带 ACK 请求的命令会先回一条 RESP_ACK 再回响应，
 *    固定读第 0 帧会读到 ACK（payload[0] 是序号 34），断言全错 —— 实测踩过。 */
static int last_reply(uint8_t cmd, proto_frame_t *out)
{
    int i;
    for (i = stub_cap_count() - 1; i >= 0; i--)
    {
        if (stub_cap_get(i, out) && out->cmd == cmd) { return 1; }
    }
    return 0;
}

static void reset_all(void)
{
    state_init();
    dispatch_init();
    stub_link_setup();
    link_init_all();                    /* 与实机相同，由驱动初始化链路表 */
    L2 = link_get(LINK_UART2);
    L3 = link_get(LINK_UART3);
    LE = link_get(LINK_ETH);
    if (L2 == NULL || L3 == NULL || LE == NULL) {
        /* 不计入断言数（reset_all 会被调很多次），但必须**立刻炸掉**：
         * 真机上这个状态就是"网口全死 + 回读全死 + 日志全死"。 */
        printf("\n\033[31mFATAL\033[0m link_get() 返回 NULL —— "
               "link_init_all() 的初始化顺序错了（必须先 init 再拷进 g_link[]）\n");
        exit(1);
    }
    state_set_smooth(0, 1, 0);          /* 默认关细分，便于断言 */
}

static void advance_ms(uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
    {
        state_tick_1ms();
        dispatch_tick_1ms();
    }
}

/* ============================ 测试 ============================ */

static void t0_link_lifecycle(void)
{
    uint8_t frame[PROTO_MAX_FRAME];
    uint16_t len;
    proto_stats_t stats;

    printf("  [0] 冷启动链路注册、接收活跃状态与异步广播使用同一对象\n");
    reset_all();
    CHECK(L2 != NULL && L3 != NULL && LE != NULL);
    if (L2 == NULL || L3 == NULL || LE == NULL) { return; }
    CHECK_EQ(link_active_id(), LINK_NONE);

    advance_ms(25u);
    len = proto_build(frame, CMD_GET_VERSION, 0u, 0u, NULL, 0u);
    /* 模拟 USART2 DMA/IDLE 中断：驱动持有的对象应立即反映到公共链路表。 */
    g_link_uart2.rx_bytes += len;
    g_link_uart2.last_rx_ms = state_now_ms();
    dispatch_feed(&g_link_uart2, frame, len);
    CHECK_EQ(link_active_id(), LINK_UART2);
    CHECK_EQ(link_idle_ms(), 0u);
    advance_ms(12u);
    CHECK_EQ(link_idle_ms(), 12u);
    dispatch_fill_stats(&stats);
    CHECK_EQ(stats.link_active, LINK_UART2);
    CHECK_EQ(stats.idle_ms, 12u);

    stub_cap_reset();
    dispatch_async_event(EVT_LINK_UP, LINK_UART2);
    CHECK_EQ(stub_cap_count_cmd(ASYNC_EVENT), 3);

    /* 运行期掉线应立即阻止公共广播发送，不能继续使用旧副本。 */
    g_link_eth.up = 0u;
    stub_cap_reset();
    dispatch_async_event(EVT_LINK_DOWN, LINK_ETH);
    CHECK_EQ(stub_cap_count_cmd(ASYNC_EVENT), 2);
}

static void t1_dual_protocol_identical(void)
{
    proto_frame_t f;
    uint8_t pl[4] = { 0x0A, 0x00, 0xF6, 0xFF };     /* dx=10 dy=-10 */

    printf("  [1] ★ 双协议同帧格式：串口与网口行为字节级一致\n");

    /* 串口 */
    reset_all();
    feed(L2, CMD_MOVE, 0, 0, pl, 4);
    pump();
    CHECK_EQ(g_out.dx, 10);
    CHECK_EQ(g_out.dy, -10);

    {
        uint32_t rx2 = L2->rx.ok_frames;
        CHECK_EQ(rx2 > 0, 1);
    }

    /* 网口：同样的帧，同样的效果 */
    reset_all();
    feed(LE, CMD_MOVE, 0, 0, pl, 4);
    pump();
    CHECK_EQ(g_out.dx, 10);
    CHECK_EQ(g_out.dy, -10);

    /* 两条链路的统计各自独立 */
    CHECK_EQ(LE->rx.ok_frames > 0, 1);
    CHECK_EQ(L2->rx.ok_frames, 0);      /* 这次没走串口 */

    /* 三条链路都能独立解析，不互相串扰 */
    reset_all();
    feed(L3, CMD_MOVE, 0, 0, pl, 4);
    pump();
    CHECK_EQ(g_out.dx, 10);

    (void)f;
}

static void t2_ack_free(void)
{
    uint8_t pl[4] = { 1, 0, 0, 0 };

    printf("  [2] 默认 ACK-free：不发任何回包\n");
    reset_all();
    feed(L2, CMD_MOVE, 0x03, 0 /* ack=0 */, pl, 4);
    pump();
    CHECK_EQ(g_out.dx, 1);
    CHECK_EQ(stub_cap_count(), 0);           /* ★ 一个字节都没回 */

    printf("  [3] SEQ.bit7 置位才回 ACK\n");
    reset_all();
    feed(L2, CMD_MOVE, 0x05, 1 /* ack=1 */, pl, 4);
    CHECK_EQ(stub_cap_count(), 1);
    {
        proto_frame_t f;
        CHECK_EQ(stub_cap_get(0, &f), 1);
        CHECK_EQ(f.cmd, RESP_ACK);
        CHECK_EQ(f.len, 1);
        CHECK_EQ(f.payload[0], 0x05);        /* 回显序号 */
    }

    printf("  [4] 未知命令 + ACK → NAK(UNSUPPORTED)\n");
    reset_all();
    feed(L2, 0x7E /* 未定义 */, 0x09, 1, NULL, 0);
    CHECK_EQ(stub_cap_count(), 1);
    {
        proto_frame_t f;
        CHECK_EQ(stub_cap_get(0, &f), 1);
        CHECK_EQ(f.cmd, RESP_NAK);
        CHECK_EQ(f.payload[0], 0x09);
        CHECK_EQ(f.payload[1], NAK_UNSUPPORTED);
    }

    printf("  [5] 未知命令 + 不请求 ACK → 静默丢弃\n");
    reset_all();
    feed(L2, 0x7E, 0x09, 0, NULL, 0);
    CHECK_EQ(stub_cap_count(), 0);

    printf("  [6] CRC 错帧：不执行、不回包、解析器能恢复\n");
    reset_all();
    {
        uint8_t frame[PROTO_MAX_FRAME];
        uint16_t len = proto_build(frame, CMD_MOVE, 0, 1, pl, 4);
        frame[len - 1] ^= 0xFF;              /* 破坏 CRC */
        dispatch_feed(L2, frame, len);
        pump();
        CHECK_EQ(g_out.dx, 0);               /* 没执行 */
        CHECK_EQ(stub_cap_count(), 0);       /* 没回包 */

        /* 紧接着一帧好的，必须能正常处理 */
        feed(L2, CMD_MOVE, 0, 1, pl, 4);
        pump();
        CHECK_EQ(g_out.dx, 1);
        CHECK_EQ(stub_cap_count(), 1);
    }
}

static void t3_command_mapping(void)
{
    uint8_t pl[8];
    proto_frame_t f;

    printf("  [7] MOVE / CANCEL_MOVE\n");
    reset_all();
    pl[0] = 20; pl[1] = 0; pl[2] = 0; pl[3] = 0;
    feed(L2, CMD_MOVE, 0, 0, pl, 4);
    feed(L2, CMD_MOVE, 0, 0, pl, 4);   /* 累积 40 */
    feed(L2, CMD_CANCEL_MOVE, 0, 0, NULL, 0);
    pump();
    CHECK_EQ(g_out.dx, 0);                        /* 被 cancel 清掉 */

    printf("  [8] ★ MOVE_BATCH 逐段回放（一个上报节拍只出一段）\n");
    reset_all();
    {
        /* 载荷格式：u8 n, 然后 n 组 (i16 dx, i16 dy)，共 1 + n*4 字节 */
        uint8_t p[13];
        p[0] = 3;
        p[1] = 5; p[2] = 0; p[3] = 0; p[4] = 0;      /* 段0 = (5, 0) */
        p[5] = 6; p[6] = 0; p[7] = 0; p[8] = 0;      /* 段1 = (6, 0) */
        p[9] = 7; p[10] = 0; p[11] = 0; p[12] = 0;   /* 段2 = (7, 0) */
        feed(L2, CMD_MOVE_BATCH, 0, 0, p, 13);
    }
    CHECK_EQ(state_inj_pending_segments(), 3);

    /* ★ 逐段：每个节拍恰好出一段，而不是一次出 18 */
    pump(); CHECK_EQ(g_out.dx, 5);
    pump(); CHECK_EQ(g_out.dx, 6);
    pump(); CHECK_EQ(g_out.dx, 7);
    pump(); CHECK_EQ(g_out.dx, 0);                   /* 段空了 */
    CHECK_EQ(state_inj_pending_segments(), 0);

    printf("  [8b] CANCEL_MOVE 同时清掉待回放的段\n");
    reset_all();
    {
        uint8_t p[9];
        p[0] = 2;
        p[1] = 4; p[2] = 0; p[3] = 0; p[4] = 0;
        p[5] = 4; p[6] = 0; p[7] = 0; p[8] = 0;
        feed(L2, CMD_MOVE_BATCH, 0, 0, p, 9);
    }
    CHECK_EQ(state_inj_pending_segments(), 2);
    feed(L2, CMD_CANCEL_MOVE, 0, 0, NULL, 0);
    CHECK_EQ(state_inj_pending_segments(), 0);
    pump();
    CHECK_EQ(g_out.dx, 0);

    printf("  [8d] ★ 一次喂入多帧必须**全部**执行（2026-10-15 修复的尾帧滞留）\n");
    reset_all();
    {
        /* 上位机把三条命令连着写出去，串口桥/UDP 一包里就会有几帧。
         * 修复前 dispatch_feed 只处理第一帧，其余要等下一批字节才执行 ——
         * 对"移动发出的时刻必须可标定"是直接冲突。 */
        uint8_t buf[3 * 11];
        uint8_t one[4];
        uint16_t n = 0u;
        one[0] = 10; one[1] = 0; one[2] = 0; one[3] = 0;      /* dx = 10 */
        n += proto_build(&buf[n], CMD_MOVE, 1, 0, one, 4);
        n += proto_build(&buf[n], CMD_MOVE, 2, 0, one, 4);
        n += proto_build(&buf[n], CMD_MOVE, 3, 0, one, 4);
        CHECK(n == 33u);
        dispatch_feed(L2, buf, n);                            /* 一次喂入 3 帧 */
        CHECK_EQ(g_inj.queue_dx, 30);                         /* 三帧都要算上 */
    }

    printf("  [8e] 帧之间夹噪声/夹半个帧也不能漏掉后面的完整帧\n");
    reset_all();
    {
        uint8_t buf[64];
        uint8_t one[4];
        uint16_t n = 0u;
        one[0] = 7; one[1] = 0; one[2] = 0; one[3] = 0;
        buf[n++] = 0x00; buf[n++] = 0xFF;                     /* 噪声 */
        n += proto_build(&buf[n], CMD_MOVE, 1, 0, one, 4);
        buf[n++] = 0xA5; buf[n++] = 0x5C;                     /* 半截魔数 */
        n += proto_build(&buf[n], CMD_MOVE, 2, 0, one, 4);
        dispatch_feed(L2, buf, n);
        CHECK_EQ(g_inj.queue_dx, 14);
    }

    printf("  [8c] 单段 MOVE 仍然是立即生效（不走段队列）\n");
    reset_all();
    pl[0] = 3; pl[1] = 0; pl[2] = 0; pl[3] = 0;
    feed(L2, CMD_MOVE, 0, 0, pl, 4);
    CHECK_EQ(state_inj_pending_segments(), 0);
    pump();
    CHECK_EQ(g_out.dx, 3);

    printf("  [9] BUTTON_ABS / WHEEL / KEY_ABS\n");
    reset_all();
    pl[0] = BTN_L | BTN_R;
    feed(L2, CMD_BUTTON_ABS, 0, 0, pl, 1);
    pl[0] = (uint8_t)(int8_t)(-3);
    feed(L2, CMD_WHEEL, 0, 0, pl, 1);
    pl[0] = 0x02; pl[1] = 0x04;
    pl[2] = pl[3] = pl[4] = pl[5] = pl[6] = 0;
    feed(L2, CMD_KEY_ABS, 0, 0, pl, 7);
    pump();
    CHECK_EQ(g_out.btn_mask, BTN_L | BTN_R);
    CHECK_EQ(g_out.wheel, -3);
    CHECK_EQ(g_out.kbd_mod, 0x02);
    CHECK_EQ(g_out.kbd_keys[0], 0x04);

    printf("  [10] BUTTON_SINGLE 按下再松开\n");
    reset_all();
    pl[0] = 1; pl[1] = 1;                        /* 左键按下 */
    feed(L2, CMD_BUTTON_SINGLE, 0, 0, pl, 2);
    pump();
    CHECK_EQ(g_out.btn_mask, BTN_L);
    pl[0] = 1; pl[1] = 0;                        /* 松开 */
    feed(L2, CMD_BUTTON_SINGLE, 0, 0, pl, 2);
    pump();
    CHECK_EQ(g_out.btn_mask, 0);

    printf("  [11] CLICK 固件内自动弹起\n");
    reset_all();
    pl[0] = 1; pl[1] = 20; pl[2] = 0;            /* 左键，20ms */
    feed(L2, CMD_CLICK, 0, 0, pl, 3);
    pump();
    CHECK_EQ(g_out.btn_mask, BTN_L);
    advance_ms(25);
    pump();
    CHECK_EQ(g_out.btn_mask, 0);

    printf("  [12] KEY_TAP 固件内自动弹起\n");
    reset_all();
    pl[0] = 0x00; pl[1] = 0x1A; pl[2] = 15; pl[3] = 0;   /* 'W'，15ms */
    feed(L2, CMD_KEY_TAP, 0, 0, pl, 4);
    pump();
    CHECK_EQ(g_out.kbd_keys[0], 0x1A);
    advance_ms(20);
    pump();
    CHECK_EQ(g_out.kbd_keys[0], 0);

    (void)f;
}

static void t4_mask_end_to_end(void)
{
    uint8_t pl[4];
    uint8_t keys[6] = { 0 };

    printf("  [13] ★ 端到端 R1：屏蔽真实左键，注入左键照发\n");
    reset_all();
    pl[0] = 1; pl[1] = 1;                        /* MASK_BUTTON(1, on) */
    feed(L2, CMD_MASK_BUTTON, 0, 0, pl, 2);

    state_real_set_buttons(BTN_L);
    pump();
    CHECK_EQ(g_out.btn_mask, 0);                 /* 真实被挡 */

    pl[0] = BTN_L;
    feed(L2, CMD_BUTTON_ABS, 0, 0, pl, 1);
    pump();
    CHECK_EQ(g_out.btn_mask, BTN_L);             /* ★ 注入不被屏蔽 */
    CHECK_EQ(state_real_button_report(), BTN_L); /* R3：真实值仍可读 */

    printf("  [14] ★ 端到端 R2：屏蔽 X 轴后解除，不补发积压\n");
    reset_all();
    pl[0] = 0; pl[1] = 1;                        /* MASK_AXIS(X, on) */
    feed(L2, CMD_MASK_AXIS, 0, 0, pl, 2);

    state_real_add_move(150, 0, 0);              /* 屏蔽期间人手移 150px */
    pump();
    CHECK_EQ(g_out.dx, 0);

    pl[0] = 0; pl[1] = 0;                        /* 解除 */
    feed(L2, CMD_MASK_AXIS, 0, 0, pl, 2);
    pump();
    CHECK_EQ(g_out.dx, 0);                       /* ★★ 绝不补发 */

    printf("  [15] ★ MASK_KBD_TIME 时效到期自动解除\n");
    reset_all();
    keys[0] = 0x04;
    state_real_set_keyboard(0, keys);
    pl[0] = 40; pl[1] = 0;                       /* 40ms */
    feed(L2, CMD_MASK_KBD_TIME, 0, 0, pl, 2);
    pump();
    CHECK_EQ(g_out.kbd_keys[0], 0);              /* 被屏蔽 */
    advance_ms(50);
    pump();
    CHECK_EQ(g_out.kbd_keys[0], 0x04);           /* ★ 自动恢复 */
}

static void t5_watchdog(void)
{
    uint8_t pl[4] = { 9, 0, 0, 0 };
    proto_frame_t f;
    uint8_t tmo[2];
    (void)f;   /* 断连保护的用例改成看状态而不是看回包了 */

    printf("  [16] ★ 断连保护：静默超时后停注入\n");
    reset_all();
    tmo[0] = 100; tmo[1] = 0;                    /* 100ms */
    feed(L2, CMD_SET_TIMEOUT, 0, 0, tmo, 2);
    CHECK_EQ(test_inject_timeout(), 100);

    feed(L2, CMD_MOVE, 0, 0, pl, 4);
    pump();
    CHECK_EQ(g_out.dx, 9);
    CHECK_EQ(test_inject_allowed(), 1);

    advance_ms(150);                             /* 静默 150ms > 100ms */
    CHECK_EQ(test_inject_allowed(), 0);          /* ★ 已进入保护 */

    printf("  [17] ★ 保护期间回来的命令【不被拒绝】，而是先清过期状态再放行\n");
    stub_cap_reset();
    /* 先制造一份"过期残留"：注入位移 + 注入按键都挂上 */
    pl[0] = 40; pl[1] = 0; pl[2] = 0; pl[3] = 0;
    feed(L2, CMD_MOVE, 0x10, 0, pl, 4);
    pl[0] = BTN_L;
    feed(L2, CMD_BUTTON_ABS, 0x10, 0, pl, 1);

    /* 再静默超过阈值（此时节拍会把 s_inject_allowed 置 0 并 panic 一次） */
    advance_ms(150);
    CHECK_EQ(test_inject_allowed(), 0);

    /* 现在发一条**新的**位移。旧实现会回 NAK_BUSY 把它拒掉，
     * 后果是"每次停顿后的第一帧永远丢失"——必须不能这样。 */
    pl[0] = 7; pl[1] = 0; pl[2] = 0; pl[3] = 0;
    feed(L2, CMD_MOVE, 0x11, 1 /* 要 ACK */, pl, 4);
    pump();
    CHECK_EQ(g_out.dx, 7);                       /* ★ 这一帧必须发出去 */
    CHECK_EQ(g_out.btn_mask, 0);                 /* ★ 过期按键已被清掉，没跟着这条走 */
    CHECK_EQ(stub_cap_count_cmd(RESP_ACK), 1);   /* 正常应答，不是 NAK */
    CHECK_EQ(stub_cap_count_cmd(RESP_NAK), 0);

    printf("  [17b] 低频用法（每条间隔都超时）也必须条条可用\n");
    reset_all();
    tmo[0] = 50; tmo[1] = 0;
    feed(L2, CMD_SET_TIMEOUT, 0, 0, tmo, 2);
    {
        int i;
        int32_t total = 0;
        pl[0] = 5; pl[1] = 0; pl[2] = 0; pl[3] = 0;
        for (i = 0; i < 4; i++)
        {
            advance_ms(80);                      /* 每条之间都超过 50ms */
            feed(L2, CMD_MOVE, 0, 0, pl, 4);
            pump();
            total += g_out.dx;
        }
        /* ★ 四条全部生效，共 20 像素。旧实现会是 0 或只有少量。 */
        CHECK_EQ(total, 20);
    }

    printf("  [18] 关闭保护后注入恢复\n");
    pl[0] = 9; pl[1] = 0; pl[2] = 0; pl[3] = 0;   /* 显式重设，别依赖前面用例留下的值 */
    feed(L2, CMD_MOVE, 0, 0, pl, 4);
    pump();
    CHECK_EQ(g_out.dx, 9);

    printf("  [19] ★ 保护触发时清注入，但【不动真实输入】\n");
    reset_all();
    tmo[0] = 50; tmo[1] = 0;
    feed(L2, CMD_SET_TIMEOUT, 0, 0, tmo, 2);
    feed(L2, CMD_MOVE, 0, 0, pl, 4);
    state_real_add_move(7, 8, 0);
    state_real_set_buttons(BTN_R);

    advance_ms(80);                              /* 触发保护 → 内部调 panic */
    pump();
    CHECK_EQ(g_out.dx, 7);                       /* ★ 真实位移还在 */
    CHECK_EQ(g_out.dy, 8);
    CHECK_EQ(g_out.btn_mask, BTN_R);             /* ★ 真实按键还在 */
    CHECK_EQ(test_inject_allowed(), 0);

    printf("  [20] PANIC 命令：清注入 + 释放注入键，不动真实输入\n");
    reset_all();
    feed(L2, CMD_MOVE, 0, 0, pl, 4);
    pl[0] = BTN_L;
    feed(L2, CMD_BUTTON_ABS, 0, 0, pl, 1);
    state_real_add_move(11, 0, 0);
    state_real_set_buttons(BTN_R);
    /* ★ 这里**不能**先 pump()：那会把真实累积取走，
     * 后面的断言就验不出"真实输入未被 PANIC 影响"了。 */
    feed(L2, CMD_PANIC, 0, 0, NULL, 0);
    pump();
    CHECK_EQ(g_out.dx, 11);                      /* 真实保留 */
    CHECK_EQ(g_out.btn_mask, BTN_R);             /* 注入左键已释放 */
}

static void t6_config_and_query(void)
{
    uint8_t pl[8];
    uint8_t keys[6] = { 0 };
    proto_frame_t f;
    proto_stats_t st;

    printf("  [21] SET_PASSMODE 透传模式切换\n");
    reset_all();
    pl[0] = PASS_MOUSE_ONLY;
    feed(L2, CMD_SET_PASSMODE, 0, 0, pl, 1);
    state_real_add_move(5, 5, 0);
    keys[0] = 0x04;
    state_real_set_keyboard(0, keys);
    pump();
    CHECK_EQ(g_out.dx, 5);                       /* 鼠标透传 */
    CHECK_EQ(g_out.kbd_keys[0], 0);              /* 键盘不透传 */

    printf("  [22] SET_SMOOTH 细分开关\n");
    reset_all();
    pl[0] = 1; pl[1] = 4; pl[2] = 8;
    feed(L2, CMD_SET_SMOOTH, 0, 0, pl, 3);
    pl[0] = 100; pl[1] = 0; pl[2] = 0; pl[3] = 0;
    feed(L2, CMD_MOVE, 0, 0, pl, 4);
    pump();
    CHECK(g_out.dx < 100);                       /* 被细分了 */
    CHECK(g_out.dx > 0);

    printf("  [23] GET_VERSION 回包：版本 / 身份 / ★ u32 能力位 / ★ 序号回显\n");
    reset_all();
    feed(L2, CMD_GET_VERSION, 0x21, 1, NULL, 0);
    CHECK_EQ(stub_cap_get(0, &f), 1);
    CHECK_EQ(f.cmd, RESP_VERSION);
    /* ★ 负载 = 11 字节字段 + 1 字节序号回显（见 proto.h） */
    CHECK_EQ(f.len, RESP_VERSION_LEN + RESP_SEQ_ECHO_LEN);
    CHECK_EQ(f.payload[RESP_VERSION_LEN], 0x21u & PROTO_SEQ_MASK);   /* ★ 回显请求 SEQ */
    CHECK_EQ(u16(&f.payload[0]), FW_VERSION);
    CHECK_EQ(u16(&f.payload[2]), DEF_USB_VID);
    CHECK_EQ(u16(&f.payload[4]), DEF_USB_PID);
    {
        /* ★ 能力位必须是 u32 且与 mouse_driver::Capability 逐位一致 */
        uint32_t caps = (uint32_t)f.payload[6] | ((uint32_t)f.payload[7] << 8) |
                        ((uint32_t)f.payload[8] << 16) | ((uint32_t)f.payload[9] << 24);
        CHECK_EQ(caps, FW_CAPABILITIES);
        CHECK_EQ(caps, 0x1FFu);                 /* 9 个能力位全支持 */
        CHECK(caps & CAP_MOVE);
        CHECK(caps & CAP_KEYBOARD);
        CHECK(caps & CAP_PHYSICAL_READ);
        CHECK(caps & CAP_KEYBOARD_MASK);
    }
    CHECK_EQ(f.payload[10], PASS_BOTH);

    printf("  [24] GET_STATS 回包长度 / 字段 / ★ 序号回显与故障码\n");
    reset_all();
    stub_set_fault(0xE4u);                     /* 假装配置页回读失败 */
    feed(LE, CMD_GET_STATS, 0x5Au, 1, NULL, 0);
    CHECK_EQ(stub_cap_get(0, &f), 1);
    CHECK_EQ(f.cmd, RESP_STATS);
    /* ★ 负载 = 结构体 + 1 字节序号回显 */
    CHECK_EQ(f.len, sizeof(proto_stats_t) + RESP_SEQ_ECHO_LEN);
    CHECK_EQ(f.payload[sizeof(proto_stats_t)], 0x5Au & PROTO_SEQ_MASK);
    memcpy(&st, f.payload, sizeof(st));
    CHECK_EQ(st.fw_ver, FW_VERSION);
    CHECK_EQ(st.pass_mode, PASS_BOTH);
    /* ★ 故障码要真的带上去（原来是保留字节 pad0） */
    CHECK_EQ(st.fault_code, 0xE4u);

    printf("  [24b] ★ 工作模式（透传/性能）与 API 版本协商\n");
    reset_all();
    stub_mode_reset();
    feed(L2, CMD_GET_API_VERSION, 0x3Cu, 1, NULL, 0);
    CHECK_EQ(stub_cap_get(0, &f), 1);
    CHECK_EQ(f.cmd, RESP_API_VERSION);
    CHECK_EQ(f.len, 4u);
    CHECK_EQ(u16(&f.payload[0]), FW_API_VERSION);
    CHECK_EQ(f.payload[2], MODE_DEFAULT);                 /* 默认性能模式 */
    CHECK_EQ(f.payload[3], 0x3Cu & PROTO_SEQ_MASK);       /* 序号回显 */
    {
        const uint8_t query[10]={0};
        feed(L2,CMD_GET_HID_DIAG,0x3Du,1,query,sizeof(query));
        CHECK_EQ(last_reply(RESP_HID_DIAG,&f),1);CHECK_EQ(f.len,61u);
        CHECK_EQ(f.payload[0],1u);CHECK_EQ(f.payload[1],0u);CHECK_EQ(f.payload[60],0x3Du);
        feed(L2,CMD_GET_HID_DIAG,0x3Eu,1,query,9u);
        CHECK_EQ(last_reply(RESP_NAK,&f),1);CHECK_EQ(f.payload[1],NAK_BAD_LEN);
    }

    /* 切到透传模式 */
    {
        uint8_t pay[1];
        pay[0] = MODE_PASSTHROUGH;
        feed(L2, CMD_SET_MODE, 0x11, 1, pay, 1);
        CHECK_EQ(dev_hid_get_mode(), MODE_PASSTHROUGH);
        CHECK_EQ(stub_mode_set_calls(), 1u);              /* 状态确实被设置了一次 */
    }

    /* 同一个值再发一次 → 不该再设一遍（否则白重建克隆 + 白重连一次） */
    {
        uint8_t pay[1];
        pay[0] = MODE_PASSTHROUGH;
        feed(L2, CMD_SET_MODE, 0x12, 1, pay, 1);
        CHECK_EQ(stub_mode_set_calls(), 1u);
    }

    /* 非法值必须拒绝，保留当前模式，避免误触发重新枚举。 */
    {
        uint8_t pay[1];
        pay[0] = 0x7Fu;
        feed(L2, CMD_SET_MODE, 0x13, 1, pay, 1);
        CHECK_EQ(dev_hid_get_mode(), MODE_PASSTHROUGH);
        CHECK_EQ(stub_mode_set_calls(), 1u);
        CHECK_EQ(last_reply(RESP_NAK, &f), 1);
        CHECK_EQ(f.payload[1], NAK_BAD_PARAM);
    }

    printf("  [24c] ★ 新增命令：三态查询 / 连点 / 连发 / 静默点击 / 多键 / 整帧 / 拒因\n");
    reset_all();

    /* 三态按键来源：真实 0x01 + 注入 0x02 → 按键1=1(真实) 按键2=2(注入) */
    state_real_set_buttons(0x01u);
    state_inj_set_buttons(0x02u);
    feed(L2, CMD_GET_BUTTON_SRC, 0x21, 1, NULL, 0);
    CHECK_EQ(last_reply(RESP_BUTTON_SRC, &f), 1);
    CHECK_EQ(f.len, 6u);
    CHECK_EQ(f.payload[0], 1u);                  /* 按键1 = 只有真实 */
    CHECK_EQ(f.payload[1], 2u);                  /* 按键2 = 只有注入 */
    CHECK_EQ(f.payload[2], 0u);
    CHECK_EQ(f.payload[5], 0x21u & PROTO_SEQ_MASK);

    /* 单键三态查询 */
    {
        uint8_t pay[1];
        pay[0] = 0x04u;                          /* HID 'A' */
        keys[0] = 0x04u;
        state_real_set_keyboard(0u, keys);
        feed(L2, CMD_QUERY_KEY, 0x22, 1, pay, 1);
        CHECK_EQ(last_reply(RESP_KEY_STATE, &f), 1);
        CHECK_EQ(f.payload[0], 1u);
    }

    /* 连点调度 / 连发 / 静默点击 / 多键 / 整帧：都要能收下且不报错 */
    {
        uint8_t pay[6];
        pay[0] = 1u; pay[1] = 3u; pay[2] = 0x05u; pay[3] = 0x00u; pay[4] = 0x05u; pay[5] = 0x00u;
        feed(L2, CMD_CLICK_SCHED, 0x23, 0, pay, 6);
        CHECK_EQ(g_inj.has_sched, 1u);
        CHECK_EQ(g_inj.sched_left, 3u);
    }
    {
        uint8_t pay[3];
        pay[0] = 1u; pay[1] = 0x08u; pay[2] = 0x00u;
        feed(L2, CMD_TURBO, 0x24, 0, pay, 3);
        CHECK_EQ(g_inj.turbo_period, 8u);
    }
    {
        uint8_t pay[7];
        pay[0] = 0x0Au; pay[1] = 0x00u; pay[2] = 0x00u; pay[3] = 0x00u;
        pay[4] = 1u;    pay[5] = 0x05u; pay[6] = 0x00u;
        feed(L2, CMD_SILENT_CLICK, 0x25, 0, pay, 7);
        CHECK_EQ(g_inj.silent_phase, 1u);
        CHECK_EQ(g_inj.raw_dx, 10);
    }
    {
        uint8_t pay[6];
        pay[0] = 3u; pay[1] = 0x02u; pay[2] = 0u;
        pay[3] = 0x04u; pay[4] = 0x05u; pay[5] = 0x06u;
        feed(L2, CMD_KEY_MULTI, 0x26, 0, pay, 6);
        CHECK_EQ(g_inj.kbd_mod, 0x02u);
        CHECK_EQ(g_inj.kbd_keys[0], 0x04u);
    }
    {
        uint8_t pay[8];
        pay[0] = 0x05u; pay[1] = 0x0Bu; pay[2] = 0x00u;
        pay[3] = 0xFCu; pay[4] = 0xFFu;              /* -4 */
        pay[5] = 0u;  pay[6] = 0u;  pay[7] = 0u;
        feed(L2, CMD_MOUSE_RAW_FRAME, 0x27, 0, pay, 8);
        CHECK_EQ(g_inj.btn_mask, 0x05u);
        /* 静默点击那 10 也走直达通道，所以这里是累计后的值 */
        CHECK_EQ(g_inj.raw_dx, 21);
        CHECK_EQ(g_inj.raw_dy, -4);
    }

    /* ★★ 轴向编号必须**向后兼容**：2..5 仍是 X+/X-/Y+/Y-（最初发布就这样），
     *   滚轮追加在 8/9/10。这里把"兼容性"本身钉成回归。 */
    {
        uint8_t pay[2];
        pay[0] = 2u; pay[1] = 1u;                    /* 2 = X+（旧编号，含义不变） */
        feed(L2, CMD_MASK_AXIS, 0x28, 0, pay, 2);
        CHECK_EQ(g_mask.axis_dir_mask, 0x01u);

        pay[0] = 8u; pay[1] = 1u;                    /* 8 = 滚轮整轴（新增） */
        feed(L2, CMD_MASK_AXIS, 0x2A, 0, pay, 2);
        CHECK_EQ(g_mask.axis_mask & 0x04u, 0x04u);

        pay[0] = 9u; pay[1] = 1u;                    /* 9 = W+（新增） */
        feed(L2, CMD_MASK_AXIS, 0x2B, 0, pay, 2);
        CHECK_EQ(g_mask.axis_dir_mask, (uint8_t)(0x01u | 0x10u));

        pay[0] = 10u; pay[1] = 1u;                   /* 10 = W-（新增） */
        feed(L2, CMD_MASK_AXIS, 0x2C, 0, pay, 2);
        CHECK_EQ(g_mask.axis_dir_mask, (uint8_t)(0x01u | 0x10u | 0x20u));

        pay[0] = 6u; pay[1] = 1u;                    /* 6/7 未分配 → 记拒因，不改状态 */
        feed(L2, CMD_MASK_AXIS, 0x29, 0, pay, 2);
        CHECK_EQ(g_mask.axis_dir_mask, (uint8_t)(0x01u | 0x10u | 0x20u));

        pay[0] = 11u; pay[1] = 1u;                   /* 11 非法 */
        feed(L2, CMD_MASK_AXIS, 0x2D, 0, pay, 2);
        CHECK_EQ(g_mask.axis_dir_mask, (uint8_t)(0x01u | 0x10u | 0x20u));
    }

    /* 拒因记录：发几条坏命令，再看能不能读回来 */
    {
        uint8_t pay[2];
        pay[0] = 1u; pay[1] = 1u;
        feed(L2, 0x7Fu /* 不存在的命令 */, 0x2A, 0, NULL, 0);
        feed(L2, CMD_QUERY_KEY, 0x2B, 0, NULL, 0);   /* 缺载荷 */
        feed(L2, CMD_CLICK_SCHED, 0x2C, 0, pay, 2);  /* 载荷太短 */
        feed(L2, CMD_GET_REJECTS, 0x2D, 1, NULL, 0);
        CHECK_EQ(last_reply(RESP_REJECTS, &f), 1);
        CHECK(f.payload[0] >= 3u);                   /* 至少记下刚才三条 */
        {
            uint8_t n = f.payload[0], i, saw_unknown = 0, saw_short = 0;
            for (i = 0u; i < n; i++)
            {
                const uint8_t cmd    = f.payload[1u + i * 4u];
                const uint8_t reason = f.payload[2u + i * 4u];
                if (cmd == 0x7Fu && reason == 2u) { saw_unknown = 1; }   /* 未知命令 */
                if (cmd == CMD_QUERY_KEY && reason == 3u) { saw_short = 1; } /* 载荷长度 */
            }
            CHECK_EQ(saw_unknown, 1);
            CHECK_EQ(saw_short, 1);
        }
        CHECK_EQ(f.payload[1u + f.payload[0] * 4u], 0x2Du & PROTO_SEQ_MASK);  /* 序号回显 */
    }

    printf("  [24d] ★ 关闭克隆必须真的清掉（不能只发个事件就重连）\n");
    reset_all();
    stub_mode_reset();
    {
        uint8_t pay[5];
        pay[0] = 0u;                       /* 0 = 本地身份 */
        pay[1] = 0x34u; pay[2] = 0x12u;    /* vid */
        pay[3] = 0x78u; pay[4] = 0x56u;    /* pid */
        feed(L2, CMD_SET_IDENTITY, 0x31, 0, pay, 5);

        /* 命令只是置了延迟位（重活由主循环做） */
        CHECK_EQ(stub_clone_cleared(), 0u);
        dispatch_task();                   /* 主循环：执行延迟重活 */
        CHECK_EQ(stub_clone_cleared(), 1u);/* ★ 必须清了克隆 */
    }

    printf("  [24e] ★ 身份 + 模式同时排上：只准重建一次、重连一次\n");
    reset_all();
    stub_mode_reset();
    stub_reconnect_reset();
    stub_build_clone_reset();
    {
        uint8_t pay[5];
        /* 上位机"应用板子参数"的真实顺序：先模式、后身份 */
        pay[0] = MODE_PASSTHROUGH;
        feed(L2, CMD_SET_MODE, 0x41, 0, pay, 1);
        pay[0] = 1u;                        /* 1 = 克隆 */
        pay[1] = 0x34u; pay[2] = 0x12u; pay[3] = 0x78u; pay[4] = 0x56u;
        feed(L2, CMD_SET_IDENTITY, 0x42, 0, pay, 5);

        dispatch_task();                    /* 两个延迟位一起处理 */
        CHECK_EQ(stub_build_clone_calls(), 1u);   /* ★ 只建一次克隆 */
        CHECK_EQ(stub_reconnect_calls(), 1u);     /* ★ 只重连一次（原来会两次 = 40ms 断流） */
    }

    printf("  [24f] ★ 一次下发很多命令：第 9 条之后不许卡在解析缓冲里\n");
    {
        /* 造 12 帧（超过单次上限 8）：每帧都是"屏蔽某个按键"（可观测、无副作用） */
        uint8_t cmds[12];
        uint8_t i;
        for (i = 0u; i < 12u; i++) { cmds[i] = CMD_MASK_KEY; }
        reset_all();

        /* 造 12 帧连续字节（132 字节，**远超解析缓冲的约 106 字节**） */
        {
            uint8_t  buf[PROTO_MAX_FRAME * 12];
            uint16_t len = 0u;
            uint16_t off = 0u;
            int      rounds = 0;

            for (i = 0u; i < 12u; i++)
            {
                uint8_t pay[2];
                uint8_t frame[PROTO_MAX_FRAME];
                uint16_t fl;
                pay[0] = (uint8_t)(0x04u + i);     /* 屏蔽不同的键 */
                pay[1] = 1u;
                fl = proto_build(frame, CMD_MASK_KEY, (uint8_t)(0x50u + i), 0u, pay, 2u);
                memcpy(&buf[len], frame, fl);
                len = (uint16_t)(len + fl);
            }

            /* ★ 按"返回值说了算"的方式喂：一次喂不完就接着喂剩下的
             *   （这正是 rx_drain / eth_drain_one 现在做的事）。 */
            while (off < len && rounds < 40)
            {
                const uint16_t used = dispatch_feed(L2, &buf[off], (uint16_t)(len - off));
                CHECK(used <= (uint16_t)(len - off));
                if (used == 0u)
                {
                    /* ★ 缓冲满了 → 先榨一遍（主循环每轮都会做这件事），再重试。
                     *   这就是"按返回值消费 + 主循环榨干"这套契约的真实用法。 */
                    dispatch_feed(L2, NULL, 0u);
                }
                else
                {
                    off = (uint16_t)(off + used);
                }
                rounds++;
            }
            CHECK_EQ(off, len);                    /* ★ 全部字节都被消费了 */

            /* 契约：单次调用最多 8 帧，**剩下的留在解析缓冲里**，
             * 由主循环的 dispatch_drain_inputs() 榨干（下面 dispatch_task 就是它）。 */
        }

        /* ★ 主循环榨一次：12 条命令**一条都不能丢**，缓冲也必须清空 */
        dispatch_task();
        for (i = 0u; i < 12u; i++)
        {
            const uint8_t k = (uint8_t)(0x04u + i);
            CHECK_EQ(g_mask.kbd_keymap[k >> 3] & (uint8_t)(1u << (k & 7u)),
                     1u << (k & 7u));
        }
        CHECK_EQ(L2->rx.len, 0u);          /* ★ 没有帧卡在缓冲里 */
        CHECK_EQ(L2->rx.crc_err, 0u);      /* ★ 也没有"丢头保尾"造成的丢失 */

        /* 再榨一次是幂等的（不该重复执行任何命令、也不该涨计数） */
        dispatch_task();
        CHECK_EQ(L2->rx.crc_err, 0u);
    }

    printf("  [24g] ★ 异步事件队列：深度要够一次突发，满了必须记账\n");
    {
        uint8_t i;
        reset_all();
        /* 连续请求 30 条事件（远超队列深度） */
        for (i = 0u; i < 30u; i++)
        {
            dispatch_request_async_event(EVT_HOST_DEV, i);
        }
        /* 队列深度 16 → 头 1 条被丢，其余 15 条入队；记账必须是 15 */
        CHECK_EQ(dispatch_async_drop_events(), (uint16_t)(30u - 15u));

        /* 主循环排空后必须一条不剩 */
        dispatch_task();
        CHECK_EQ(dispatch_async_drop_events(), (uint16_t)(30u - 15u));   /* 计数不再变 */

        /* 排空后还能继续用（队列没卡死） */
        dispatch_request_async_event(EVT_HOST_DEV, 0xABu);
        dispatch_task();
        {
            int found = 0;
            for (i = 0u; i < (uint8_t)stub_cap_count(); i++)
            {
                if (stub_cap_get(i, &f) && f.cmd == ASYNC_EVENT &&
                    f.len >= 2u && f.payload[1] == 0xABu) { found = 1; }
            }
            CHECK_EQ(found, 1);
        }
    }

    printf("  [24i] ★ 身份回报必须是「实际呈现」而不是「配置意图」\n");
    {
        uint8_t pay[5];
        reset_all();

        /* 配成「克隆」但桩里克隆并未生效（dev_hid_clone_active() 恒 0）
         * → 回报的必须是「板子自带」的 vid/pid，不能是桩里假装的真设备身份 */
        pay[0] = 1u; pay[1] = 0x34u; pay[2] = 0x12u; pay[3] = 0x78u; pay[4] = 0x56u;
        feed(L2, CMD_SET_IDENTITY, 0x70, 0, pay, 5);
        dispatch_task();
        feed(L2, CMD_GET_VERSION, 0x71, 0, NULL, 0);
        {
            proto_frame_t r;
            CHECK_EQ(last_reply(RESP_VERSION, &r), 1);
            if (r.len >= 6u)
            {
                const uint16_t vid = u16(&r.payload[2]);
                const uint16_t pid = u16(&r.payload[4]);
                /* 桩里 host_hid_get_identity() 给的是 0xAAAA:0xBBBB；
                 * 克隆没生效时必须**不是**它（而是自带身份） */
                CHECK(vid != 0xAAAAu || pid != 0xBBBBu);
            }
        }
    }

    printf("  [24h] ★ 配置变化观测：中断里不打日志，主循环观测到变化才打\n");
    {
        uint8_t pay[2];
        reset_all();
        dispatch_task();                    /* 首轮只建立快照 */

        /* 改工作模式（命令 → 中断上下文；日志必须由主循环补） */
        pay[0] = MODE_PASSTHROUGH;
        feed(L2, CMD_SET_MODE, 0x60, 0, pay, 1);
        dispatch_task();                    /* 主循环：延迟重活 + 观测 */
        CHECK_EQ(dev_hid_get_mode(), MODE_PASSTHROUGH);

        /* 改断连保护为 0（关闭）→ 观测到变化（只要求"进程不崩、状态正确"，
         * 日志内容由接线审计钉住"不能在中断里打"） */
        pay[0] = 0u; pay[1] = 0u;
        feed(L2, CMD_SET_TIMEOUT, 0x61, 0, pay, 2);
        dispatch_task();
        CHECK_EQ(g_cfg.inject_timeout_ms, 0u);

        /* 再观测一轮：没有变化就不该有任何副作用（幂等） */
        dispatch_task();
        dispatch_task();
        CHECK_EQ(dev_hid_get_mode(), MODE_PASSTHROUGH);
    }

    printf("  [24j] ★ 场景回归：连接 → 设置 → 瞄准 → 停火 → 断连 → 恢复\n");
    {
        uint8_t pay[8];
        int i;

        reset_all();

        /* ① 连接：订阅（板子立刻推当前故障态与克隆态） */
        pay[0] = 1u;
        feed(L2, CMD_SUB_ASYNC, 0x80, 0, pay, 1);
        dispatch_task();

        /* ② 下发设置（模式 + 上报率），并跑一轮主循环让延迟重活落地 */
        pay[0] = MODE_PASSTHROUGH;
        feed(L2, CMD_SET_MODE, 0x81, 0, pay, 1);
        pay[0] = 3u;
        feed(L2, CMD_SET_RATE, 0x82, 0, pay, 1);
        dispatch_task();
        dispatch_task();
        CHECK_EQ(dev_hid_get_mode(), MODE_PASSTHROUGH);

        /* ③ 瞄准：一连串位移（8K 节拍由 state_tick_1ms + take_output 模拟）
         *    R1：注入位移必须原样出现在输出里（细分不影响 raw） */
        {
            int32_t sum_out = 0;
            feed(L2, CMD_MOVE_RAW, 0x83, 0, (const uint8_t *)"\x14\x00\x00\x00", 4);  /* dx=20, dy=0 */
            state_tick_1ms();
            pump();
            sum_out += g_out.dx;
            CHECK_EQ(sum_out, 20);

            /* R2：屏蔽 X+ → 之后真实的向右输入不透传，注入仍照常 */
            pay[0] = 2u; pay[1] = 1u;              /* axis 2 = X+（旧编号，必须不变） */
            feed(L2, CMD_MASK_AXIS, 0x84, 0, pay, 2);
            state_real_add_move(30, 0, 0);          /* 真实向右 */
            state_inj_add_move(0, 7);               /* 注入向下 */
            state_tick_1ms();
            pump();
            CHECK_EQ(g_out.dx, 0);                  /* 真实 X+ 被挡 */
            CHECK(g_out.dy != 0);                   /* 注入不受屏蔽影响（R1） */
        }

        /* ④ 玩法命令：静默点击净位移为 0；连发关掉不留卡键 */
        {
            int32_t sum = 0;
            feed(L2, CMD_SILENT_CLICK, 0x85, 0, (const uint8_t *)"\x1E\x00\x00\x00\x01\x05\x00", 7);
            for (i = 0; i < 40; i++) { state_tick_1ms(); pump(); sum += g_out.dx; }
            CHECK_EQ(sum, 0);

            feed(L2, CMD_TURBO, 0x86, 0, (const uint8_t *)"\x01\x04\x00", 3);
            for (i = 0; i < 6; i++) { state_tick_1ms(); }
            feed(L2, CMD_TURBO, 0x87, 0, (const uint8_t *)"\x01\x00\x00", 3);
            pump();
            CHECK_EQ(g_out.btn_mask & 0x01u, 0u);
        }

        /* ⑤ 停火：注入全清；真实输入仍然可用（R3） */
        feed(L2, CMD_PANIC, 0x88, 0, NULL, 0);
        state_real_add_move(0, 5, 0);
        state_tick_1ms();
        pump();
        CHECK_EQ(g_out.dx, 0);
        CHECK(g_out.dy != 0);                       /* ★ 真实输入不受停火影响 */

        /* ⑥ 断连保护：命令静默超过阈值 → 自动停注入，但透传照旧 */
        feed(L2, CMD_SET_TIMEOUT, 0x89, 0, (const uint8_t *)"\x64\x00", 2);   /* 100ms */
        dispatch_tick_1ms();                        /* 记录"刚收到命令" */
        state_inj_add_move(40, 0);
        /* ★ 必须调 state_tick_1ms()：**毫秒时钟在它里面自增**（g_now_ms++）；
         *   dispatch_tick_1ms() 只跑守卫，不动时钟 —— 只调后者的话
         *   "静默 200ms"其实是"静默 0ms"，守卫永远不会触发（第一版就这么写错了）。 */
        for (i = 0; i < 200; i++) { state_tick_1ms(); dispatch_tick_1ms(); }
        state_real_add_move(0, 9, 0);
        state_tick_1ms();
        pump();
        CHECK_EQ(g_out.dx, 0);                      /* 注入被断连保护清掉 */
        CHECK(g_out.dy != 0);                       /* 真实输入还在（架构要求） */

        /* ⑦ 恢复：再发一条命令 → 注入重新可用 */
        feed(L2, CMD_MOVE_RAW, 0x8A, 0, (const uint8_t *)"\x05\x00\x00\x00", 4);
        dispatch_tick_1ms();
        state_tick_1ms();
        pump();
        CHECK_EQ(g_out.dx, 5);
    }

    printf("  [25] ★ SUB_ASYNC：订阅后按键变化推 ASYNC_BUTTON，且 real/inj 分开\n");
    reset_all();
    CHECK_EQ(test_sub_async(), 0);
    stub_cap_reset();
    pl[0] = 1;
    feed(L2, CMD_SUB_ASYNC, 0, 0, pl, 1);
    CHECK_EQ(test_sub_async(), 1);

    /* ★★ 2026-10-15：命令是在 UART 中断里执行的，而广播会一路走到
     *   WCHNET_SocketSend（libwchnet.a 不可重入）—— 所以订阅**不再当场广播**，
     *   而是置标志、由主循环的 dispatch_task() 发。这里两段都要断言：
     *     (1) 主循环还没跑之前，一帧都不许发出去；
     *     (2) dispatch_task() 之后，订阅时的"当前状态"要补发出来。 */
    CHECK_EQ(stub_cap_count(), 0);                   /* (1) 中断里绝不广播 */
    dispatch_task();                                 /* (2) 主循环补发 */
    CHECK_EQ(stub_cap_count_cmd(ASYNC_BUTTON), 3);   /* 3 条链路各一份 */

    stub_cap_reset();
    state_real_set_buttons(BTN_R);
    pl[0] = BTN_L;
    feed(L2, CMD_BUTTON_ABS, 0, 0, pl, 1);
    dispatch_async_buttons();                    /* 这条是"真实状态变化"的推送路径 */
    /* ★ 广播语义：异步事件向**所有可用链路**各发一份，
     *   这样上位机连串口或连网口都能收到（对应 Apotheosis 的
     *   "上位机可能同时连着串口和网口"）。所以是 3 份不是 1 份。 */
    CHECK_EQ(stub_cap_count_cmd(ASYNC_BUTTON), 3);
    {
        /* 找那一帧 ASYNC_BUTTON，检查 payload 两字节分别是 real 和 inj */
        int i;
        for (i = 0; i < stub_cap_count(); i++)
        {
            if (stub_cap_get(i, &f) && f.cmd == ASYNC_BUTTON)
            {
                CHECK_EQ(f.len, 2);
                CHECK_EQ(f.payload[0], BTN_R);   /* ★ real = 右键 */
                CHECK_EQ(f.payload[1], BTN_L);   /* ★ inj  = 左键 */
                break;
            }
        }
    }

    printf("  [26] 取消订阅后不再推送\n");
    pl[0] = 0;
    feed(L2, CMD_SUB_ASYNC, 0, 0, pl, 1);
    CHECK_EQ(test_sub_async(), 0);
    stub_cap_reset();
    dispatch_async_buttons();
    CHECK_EQ(stub_cap_count(), 0);

    printf("  [26b] ★ 命令里触发的异步事件也必须走主循环（中断里不碰协议栈）\n");
    reset_all();
    stub_cap_reset();
    pl[0] = 2;                                        /* PASS_MOUSE_ONLY */
    feed(L2, CMD_SET_PASSMODE, 0, 0, pl, 1);
    CHECK_EQ(g_cfg.pass_mode, 2);                     /* 状态立刻生效 */
    CHECK_EQ(stub_cap_count_cmd(ASYNC_EVENT), 0);      /* 但广播要等主循环 */
    dispatch_task();
    CHECK_EQ(stub_cap_count_cmd(ASYNC_EVENT), 3);
    {
        int i;
        for (i = 0; i < stub_cap_count(); i++)
        {
            if (stub_cap_get(i, &f) && f.cmd == ASYNC_EVENT)
            {
                CHECK_EQ(f.payload[0], EVT_PASS_MODE);  /* ★ 专用事件码，不再复用 EVT_STALL_MASK */
                CHECK_EQ(f.payload[1], 2);
                break;
            }
        }
    }

    printf("  [26c] ★ 切换身份：克隆结果必须报给上位机（EVT_CLONE_STATE）\n");
    reset_all();
    stub_cap_reset();
    {
        uint8_t idp[5];
        idp[0] = 1u;                       /* IDENT_CLONE */
        idp[1] = 0x6Du; idp[2] = 0x04u;    /* vid = 0x046D（真设备） */
        idp[3] = 0xC5u; idp[4] = 0xC0u;    /* pid = 0xC0C5 */
        feed(L2, CMD_SET_IDENTITY, 0, 0, idp, 5);
    }
    CHECK_EQ(stub_cap_count_cmd(ASYNC_EVENT), 0);   /* 中断里不广播 */
    dispatch_task();                                 /* 主循环：建克隆 + 收尾重连 + 上报 */
    CHECK_EQ(stub_cap_count_cmd(ASYNC_EVENT), 3);
    {
        int i;
        for (i = 0; i < stub_cap_count(); i++)
        {
            if (stub_cap_get(i, &f) && f.cmd == ASYNC_EVENT)
            {
                /* ★ arg 必须等于**桩里 dev_hid_build_clone() 的返回值**（现在桩返回 1）。
                 * 真机上"取不到真设备描述符"时会是 0，上位机据此提示用户。
                 * 这里断言的是"事件把结果如实带出去了"，不写死具体值。 */
                CHECK_EQ(f.payload[0], EVT_CLONE_STATE);
                CHECK_EQ(f.payload[1], stub_build_clone_result());
                break;
            }
        }
    }

    printf("  [27] 广播：异步事件向所有可用链路都发一份\n");
    reset_all();
    stub_cap_reset();
    dispatch_async_event(EVT_LINK_UP, LINK_ETH);
    CHECK_EQ(stub_cap_count_cmd(ASYNC_EVENT), 3); /* UART2 + UART3 + ETH */
}

static void t7_stream_boundaries(void)
{
    uint8_t wire[1536];
    uint16_t length = 0u, i;
    proto_frame_t response;
    proto_stats_t statistics;

    printf("  [28] Coalesced queries: every frame responds without a later trigger byte\n");
    reset_all();
    length += proto_build(wire + length, CMD_GET_VERSION, 10u, 0u, NULL, 0u);
    length += proto_build(wire + length, CMD_GET_STATS, 11u, 0u, NULL, 0u);
    dispatch_feed(L2, wire, length);
    CHECK_EQ(stub_cap_count_cmd(RESP_VERSION), 1);
    CHECK_EQ(stub_cap_count_cmd(RESP_STATS), 1);
    CHECK_EQ(stub_cap_get(1, &response), 1);
    CHECK_EQ(response.seq & PROTO_SEQ_MASK, 11);

    printf("  [29] Fragmented/coalesced stream crosses parser capacity\n");
    reset_all();
    length = 0u;
    for (i = 0u; i < 32u; i++)
    {
        length += proto_build(wire + length, CMD_GET_VERSION, (uint8_t)i, 0u, NULL, 0u);
    }
    /* Every split position represents a possible DMA wrap or UDP chunk boundary. */
    for (i = 0u; i <= length; i++)
    {
        reset_all();
        dispatch_feed(L2, wire, i);
        dispatch_feed(L2, wire + i, (uint16_t)(length - i));
        CHECK_EQ(stub_cap_count_cmd(RESP_VERSION), 32);
        dispatch_fill_stats(&statistics);
        CHECK_EQ(statistics.rx_frames[0], 32);
        CHECK_EQ(statistics.crc_err, 0);
    }

    printf("  [30] One full Ethernet-sized chunk drains without parser overflow\n");
    reset_all();
    length = 0u;
    for (i = 0u; i < 200u; i++)
    {
        length += proto_build(wire + length, CMD_CANCEL_MOVE, (uint8_t)i, 0u, NULL, 0u);
    }
    dispatch_feed(LE, wire, length);
    dispatch_fill_stats(&statistics);
    CHECK_EQ(statistics.rx_frames[2], 200);
    CHECK_EQ(statistics.crc_err, 0);
    CHECK_EQ(LE->rx.len, 0);
}

static void t8_validation_and_mask_numbers(void)
{
    static const uint8_t commands[][2] = {
        {CMD_MOVE,4}, {CMD_MOVE_RAW,4}, {CMD_MOVE_BATCH,1}, {CMD_MOUSE_RAW_FRAME,8},
        {CMD_BUTTON_ABS,1}, {CMD_BUTTON_SINGLE,2}, {CMD_CLICK,3},
        {CMD_CLICK_SCHED,6}, {CMD_TURBO,3}, {CMD_SILENT_CLICK,7}, {CMD_KEY_MULTI,3},
        {CMD_WHEEL,1}, {CMD_KEY_ABS,7}, {CMD_KEY_TAP,4}, {CMD_KEY_SINGLE,2},
        {CMD_MASK_BUTTON,2}, {CMD_MASK_KEY,2}, {CMD_MASK_AXIS,2},
        {CMD_MASK_KBD_TIME,2}, {CMD_SET_PASSMODE,1}, {CMD_SET_RATE,1},
        {CMD_SET_SMOOTH,2}, {CMD_SET_TIMEOUT,2}, {CMD_SET_NET,14},
        {CMD_SET_BAUD,4}, {CMD_SUB_ASYNC,1}, {CMD_SET_IDENTITY,1}, {CMD_SET_KBD_HOLD,2},
        {CMD_SET_MODE,1}, {CMD_QUERY_KEY,1}
    };
    uint8_t payload[14] = {0};
    uint8_t i, n;
    proto_frame_t response;
    printf("  [31] Truncated commands return BAD_LEN, never success ACK\n");
    for (i = 0u; i < sizeof(commands) / sizeof(commands[0]); i++)
    {
        for (n = 0u; n < commands[i][1]; n++)
        {
            reset_all();
            feed(L2, commands[i][0], 23u, 1u, payload, n);
            CHECK_EQ(stub_cap_count(), 1);
            CHECK_EQ(stub_cap_get(0, &response), 1);
            CHECK_EQ(response.cmd, RESP_NAK);
            CHECK_EQ(response.payload[0], 23);
            CHECK_EQ(response.payload[1], NAK_BAD_LEN);
        }
    }
    printf("  [32] Mask button numbers 1..5 map independently, injection still passes\n");
    for (i = 1u; i <= 5u; i++)
    {
        uint8_t bit = (uint8_t)(1u << (i - 1u));
        reset_all();
        state_real_set_buttons(31u);
        payload[0] = i; payload[1] = 1u;
        feed(L2, CMD_MASK_BUTTON, 24u, 1u, payload, 2u);
        pump();
        CHECK_EQ(g_out.btn_mask, (uint8_t)(31u & ~bit));
        CHECK_EQ(state_real_button_report(), 31);
        state_inj_set_buttons(bit);
        pump();
        CHECK_EQ(g_out.btn_mask, 31);
        payload[1] = 0u;
        feed(L2, CMD_MASK_BUTTON, 25u, 1u, payload, 2u);
        CHECK_EQ(g_mask.btn_mask, 0);
    }
}

static void t9_raw_modifiers_and_unsupported_clone(void)
{
    uint8_t payload[4]={1,8,8,0};
    proto_frame_t response;
    reset_all();
    feed(L2,CMD_SET_SMOOTH,0,0,payload,3);
    proto_put_i16(payload,100);proto_put_i16(payload+2,0);
    feed(L2,CMD_MOVE_RAW,0,0,payload,4);pump();CHECK_EQ(g_out.dx,100);
    proto_put_i16(payload,80);feed(L2,CMD_MOVE,0,0,payload,4);pump();CHECK_EQ(g_out.dx,10);
    payload[0]=0xE1;payload[1]=1;feed(L2,CMD_KEY_SINGLE,0,0,payload,2);
    pump();CHECK_EQ(g_out.kbd_mod,2);
    payload[0]=4;feed(L2,CMD_KEY_SINGLE,0,0,payload,2);feed(L2,CMD_KEY_SINGLE,0,0,payload,2);
    CHECK_EQ(g_inj.kbd_keys[0],4);CHECK_EQ(g_inj.kbd_keys[1],0);
    payload[0]=0xE1;payload[1]=0;feed(L2,CMD_KEY_SINGLE,0,0,payload,2);pump();CHECK_EQ(g_out.kbd_mod,0);
    stub_cap_reset();payload[0]=1;feed(L2,CMD_SET_IDENTITY,31,1,payload,1);
    CHECK(stub_cap_get(0,&response));CHECK_EQ(response.cmd,RESP_ACK);
    CHECK_EQ(g_cfg.ident_mode,IDENT_CLONE);
    proto_put_u16(payload,123);feed(L2,CMD_SET_TIMEOUT,0,0,payload,2);
    CHECK_EQ(g_cfg.inject_timeout_ms,123);CHECK_EQ(test_inject_timeout(),123);
}

static void t10_extended_command_rejection(void)
{
    static const struct {
        uint8_t cmd, length, reason, payload[7];
    } cases[] = {
        {CMD_CLICK_SCHED,6,NAK_BAD_PARAM,{0,1,1,0,1,0}},
        {CMD_CLICK_SCHED,6,NAK_BAD_PARAM,{6,1,1,0,1,0}},
        {CMD_TURBO,3,NAK_BAD_PARAM,{0,1,0}},
        {CMD_SILENT_CLICK,7,NAK_BAD_PARAM,{1,0,1,0,6,1,0}},
        {CMD_KEY_MULTI,3,NAK_BAD_PARAM,{0,0,0}},
        {CMD_KEY_MULTI,3,NAK_BAD_PARAM,{7,0,0}},
        {CMD_KEY_MULTI,4,NAK_BAD_PARAM,{1,0,3,4}},
        {CMD_KEY_MULTI,3,NAK_BAD_LEN,{1,0,0}},
        {CMD_KEY_MULTI,4,NAK_BAD_LEN,{2,0,0,4}},
        {CMD_SET_MODE,1,NAK_BAD_PARAM,{3}},
        {CMD_SET_MODE,1,NAK_BAD_PARAM,{255}}
    };
    uint8_t channel, i;
    proto_frame_t response;
    printf("  [34] Extended commands reject invalid payloads identically on all links\n");
    for (channel = 0u; channel < 3u; channel++)
    {
        for (i = 0u; i < sizeof(cases) / sizeof(cases[0]); i++)
        {
            link_t *link;
            uint8_t record;
            reset_all(); stub_mode_reset();
            link = channel == 0u ? L2 : channel == 1u ? L3 : LE;
            feed(link, cases[i].cmd, 57u, 1u, cases[i].payload, cases[i].length);
            CHECK_EQ(stub_cap_count(),1);
            CHECK(last_reply(RESP_NAK,&response));
            CHECK_EQ(response.payload[0],57);
            CHECK_EQ(response.payload[1],cases[i].reason);
            CHECK_EQ(stub_cap_count_cmd(RESP_ACK),0);
            CHECK_EQ(stub_mode_set_calls(),0);
            pump();
            CHECK_EQ(g_out.dx,0); CHECK_EQ(g_out.dy,0);
            CHECK_EQ(g_out.btn_mask,0); CHECK_EQ(g_out.kbd_mod,0);
            CHECK_EQ(g_out.kbd_keys[0],0);
            feed(link,CMD_GET_REJECTS,58u,0u,NULL,0u);
            CHECK(last_reply(RESP_REJECTS,&response));
            CHECK(response.payload[0] >= 1u && response.payload[0] <= 8u);
            record = (uint8_t)(1u + 4u * (response.payload[0] - 1u));
            CHECK_EQ(response.payload[record],cases[i].cmd);
            CHECK_EQ(response.payload[record+1u],cases[i].reason == NAK_BAD_LEN ? 3u : 4u);
            CHECK_EQ(response.payload[record+2u],57);
        }
    }
}

static void t11_local_identity_event(void)
{
    proto_frame_t response;
    uint8_t identity = IDENT_LOCAL;
    int i, seen = 0;
    printf("  [35] Disabling clone reports inactive rather than successful enable\n");
    reset_all(); stub_mode_reset();
    feed(L2,CMD_SET_IDENTITY,61u,0u,&identity,1u);
    dispatch_task();
    CHECK_EQ(stub_clone_cleared(),1);
    for(i=0;i<stub_cap_count();i++)
    {
        if(stub_cap_get(i,&response) && response.cmd==ASYNC_EVENT && response.payload[0]==EVT_CLONE_STATE)
        { CHECK_EQ(response.payload[1],0); seen++; }
    }
    CHECK_EQ(seen,3);
}

static void t12_baud_switch(void)
{
    uint8_t baud[4];
    proto_frame_t response;
    unsigned source;
    for(source=0;source<2;source++) {
        link_t *link;
        reset_all();stub_serial_reset();stub_network_reset();stub_cap_reset();
        link=source?L3:L2;
        stub_serial_ready(link->id,0);
        proto_put_u32(baud,1000000);
        feed(link,CMD_SET_BAUD,40,1,baud,4);
        CHECK(last_reply(RESP_ACK,&response));CHECK_EQ(stub_serial_calls(),0);
        feed(link,CMD_SAVE_CONFIG,41,1,NULL,0);
        dispatch_task();CHECK_EQ(stub_serial_source(),link->id);
        CHECK_EQ(stub_serial_calls(),0);CHECK_EQ(stub_network_saves(),0);
        advance_ms(249);dispatch_task();CHECK_EQ(stub_serial_calls(),0);
        stub_serial_ready(link->id,1);dispatch_task();
        CHECK_EQ(stub_serial_calls(),1);CHECK_EQ(stub_serial_baud(),1000000);
        CHECK_EQ(stub_network_saves(),1);CHECK_EQ(stub_serial_saved_baud(),1000000);
        dispatch_task();CHECK_EQ(stub_serial_calls(),1);CHECK_EQ(stub_network_saves(),1);
    }
    reset_all();stub_serial_reset();stub_serial_ready(LINK_UART2,0);
    proto_put_u32(baud,2000000);feed(L2,CMD_SET_BAUD,42,1,baud,4);
    advance_ms(250);dispatch_task();CHECK_EQ(stub_serial_baud(),2000000);
    reset_all();stub_serial_reset();stub_serial_ready(LINK_UART2,0);stub_serial_ready(LINK_UART3,0);
    proto_put_u32(baud,4000000);feed(LE,CMD_SET_BAUD,43,1,baud,4);
    dispatch_task();CHECK_EQ(stub_serial_baud(),4000000); // Unopened UARTs do not block UDP commands.
    reset_all();stub_serial_reset();
    proto_put_u32(baud,1000000);feed(L2,CMD_SET_BAUD,44,1,baud,4);
    feed(L2,CMD_RESET_CONFIG,45,1,NULL,0);dispatch_task();
    CHECK_EQ(stub_serial_calls(),0);dispatch_task();CHECK_EQ(stub_serial_calls(),0);
    for(source=0;source<2;source++) {
        reset_all();stub_serial_reset();stub_cap_reset();
        proto_put_u32(baud,source?12500001:115199);
        feed(L2,CMD_SET_BAUD,46,1,baud,4);dispatch_task();
        CHECK(last_reply(RESP_NAK,&response));CHECK_EQ(response.payload[1],NAK_BAD_PARAM);
        CHECK_EQ(stub_serial_calls(),0);
    }
    puts("PASS: baud ACK drains on its originating UART, bounded CTS wait, apply-before-save, reset precedence and range rejection");
}

static void t13_baud_trial(void)
{
    uint8_t trial[8];
    proto_frame_t response;
    unsigned source;
    for(source=0;source<2;source++) {
        link_t *link;
        reset_all();stub_serial_reset();stub_network_reset();
        link=source?L3:L2;
        proto_put_u32(trial,12500000);proto_put_u16(trial+4,1000);proto_put_u16(trial+6,123);
        feed(link,CMD_SET_BAUD,50,1,trial,8);dispatch_task();
        CHECK_EQ(stub_serial_baud(),12500000);
        stub_cap_reset();feed(link,CMD_SAVE_CONFIG,51,1,NULL,0);dispatch_task();
        CHECK(last_reply(RESP_NAK,&response));CHECK_EQ(response.payload[1],NAK_BUSY);
        CHECK_EQ(stub_network_saves(),0);
        feed(link,CMD_GET_VERSION,52,1,NULL,0); // An outbound reply alone never commits a trial.
        advance_ms(1000);dispatch_task();
        CHECK_EQ(stub_serial_baud(),6000000);CHECK_EQ(stub_serial_calls(),2);
    }
    reset_all();stub_serial_reset();
    proto_put_u32(trial,2000000);proto_put_u16(trial+4,1000);proto_put_u16(trial+6,321);
    feed(L2,CMD_SET_BAUD,53,1,trial,8);dispatch_task();
    proto_put_u16(trial+4,0);
    stub_cap_reset();feed(L3,CMD_SET_BAUD,54,1,trial,8);
    CHECK(last_reply(RESP_NAK,&response));CHECK_EQ(response.payload[1],NAK_BAD_PARAM);
    proto_put_u16(trial+6,322);stub_cap_reset();feed(L2,CMD_SET_BAUD,55,1,trial,8);
    CHECK(last_reply(RESP_NAK,&response));
    proto_put_u16(trial+6,321);stub_cap_reset();feed(L2,CMD_SET_BAUD,56,1,trial,8);
    CHECK(last_reply(RESP_ACK,&response));dispatch_task();advance_ms(2000);dispatch_task();
    CHECK_EQ(stub_serial_baud(),2000000);CHECK_EQ(stub_serial_calls(),1);
    stub_cap_reset();feed(L2,CMD_SET_BAUD,57,1,trial,8);
    CHECK(last_reply(RESP_ACK,&response)); // Lost confirmation ACK can be retried.
    reset_all();stub_serial_reset();proto_put_u16(trial+4,1000);
    feed(L2,CMD_SET_BAUD,57,1,trial,8);dispatch_task();advance_ms(1000);
    proto_put_u16(trial+4,0);stub_cap_reset();feed(L2,CMD_SET_BAUD,57,1,trial,8);
    CHECK(last_reply(RESP_NAK,&response));dispatch_task();CHECK_EQ(stub_serial_baud(),6000000);

    reset_all();stub_serial_reset();stub_serial_ready(LINK_UART2,0);
    proto_put_u16(trial+4,1000);
    feed(L2,CMD_SET_BAUD,58,1,trial,8);advance_ms(250);dispatch_task();
    CHECK_EQ(stub_serial_baud(),2000000);
    advance_ms(999);dispatch_task();CHECK_EQ(stub_serial_baud(),2000000);
    advance_ms(1);dispatch_task();CHECK_EQ(stub_serial_baud(),6000000);
    puts("PASS: trial starts when actually applied, rolls back without target confirmation, rejects saving/wrong source/token and accepts duplicate commit");

    reset_all();stub_serial_reset();stub_network_reset();
    feed(L2,CMD_SAVE_CONFIG,59,1,NULL,0); // Even an earlier queued save must not persist a trial.
    feed(L2,CMD_SET_BAUD,60,1,trial,8);dispatch_task();CHECK_EQ(stub_network_saves(),0);
    proto_put_u16(trial+4,0);feed(L2,CMD_SET_BAUD,61,1,trial,8);dispatch_task();
    CHECK_EQ(stub_network_saves(),1);CHECK_EQ(stub_serial_saved_baud(),2000000);
    reset_all();stub_serial_reset();proto_put_u16(trial+4,1000);
    feed(L2,CMD_SET_BAUD,62,1,trial,8);dispatch_task();
    proto_put_u32(trial,3000000);feed(L2,CMD_SET_BAUD,63,1,trial,4);dispatch_task();
    advance_ms(2000);dispatch_task();CHECK_EQ(stub_serial_baud(),3000000);
    reset_all();stub_serial_reset();proto_put_u16(trial+4,1000);
    feed(L2,CMD_SET_BAUD,64,1,trial,8);dispatch_task();
    feed(L2,CMD_RESET_CONFIG,65,1,NULL,0);dispatch_task();
    advance_ms(2000);dispatch_task();CHECK_EQ(stub_serial_calls(),1);
    reset_all();stub_serial_reset();proto_put_u16(trial+4,999);stub_cap_reset();
    feed(L2,CMD_SET_BAUD,66,1,trial,8);CHECK(last_reply(RESP_NAK,&response));
    CHECK_EQ(stub_serial_calls(),0);
    advance_ms(11);feed(L2,CMD_GET_VERSION,67,1,NULL,0);
    CHECK_EQ(L2->last_frame_ms,state_now_ms());
    puts("PASS: queued saves wait for commit, legacy setters and reset cancel a trial, invalid trial rejected and valid frames timestamped");
}

static void gamepad_delay_extension(void){
    proto_frame_t response;uint8_t delay[2];reset_all();proto_put_u16(delay,5000);
    stub_cap_reset();feed(L2,CMD_SET_GAMEPAD_DELAY,115,1,delay,2);CHECK(last_reply(RESP_ACK,&response));
    stub_cap_reset();feed(L2,CMD_GET_GAMEPAD_DELAY,116,1,NULL,0);CHECK(last_reply(RESP_GAMEPAD_DELAY,&response));
    CHECK_EQ(response.len,3);CHECK_EQ(proto_get_u16(response.payload),5000);CHECK_EQ(response.payload[2],116);
    proto_put_u16(delay,5001);stub_cap_reset();feed(L2,CMD_SET_GAMEPAD_DELAY,117,1,delay,2);CHECK(last_reply(RESP_NAK,&response));
    stub_cap_reset();feed(L2,CMD_SET_GAMEPAD_DELAY,118,1,delay,1);CHECK(last_reply(RESP_NAK,&response));
    stub_cap_reset();feed(L2,CMD_GET_GAMEPAD_DELAY,119,1,NULL,0);CHECK(last_reply(RESP_GAMEPAD_DELAY,&response));CHECK_EQ(proto_get_u16(response.payload),5000);
    puts("PASS API12 delay validation, ACK/readback/sequence and failed writes preserve state");
}
static void gamepad_per_key_delays(void){
    proto_frame_t response;uint8_t delays[GP_SWAP_DELAY_BYTES];unsigned i;reset_all();
    for(i=0;i<GP_SWAP_DELAY_COUNT;i++)proto_put_u16(delays+2*i,(uint16_t)(i*511));
    stub_cap_reset();feed(L2,CMD_SET_GAMEPAD_DELAYS,120,1,delays,sizeof(delays));CHECK(last_reply(RESP_ACK,&response));
    stub_cap_reset();feed(L2,CMD_GET_GAMEPAD_DELAYS,121,1,NULL,0);CHECK(last_reply(RESP_GAMEPAD_DELAYS,&response));
    CHECK_EQ(response.len,GP_SWAP_DELAY_BYTES+1);CHECK_EQ(response.payload[GP_SWAP_DELAY_BYTES],121);CHECK(!memcmp(delays,response.payload,sizeof(delays)));
    for(i=0;i<GP_SWAP_DELAY_COUNT;i++){uint16_t saved=proto_get_u16(delays+2*i);proto_put_u16(delays+2*i,5001);
        stub_cap_reset();feed(L2,CMD_SET_GAMEPAD_DELAYS,122,1,delays,sizeof(delays));CHECK(last_reply(RESP_NAK,&response));proto_put_u16(delays+2*i,saved);}
    stub_cap_reset();feed(L2,CMD_GET_GAMEPAD_DELAYS,123,1,NULL,0);CHECK(last_reply(RESP_GAMEPAD_DELAYS,&response));CHECK(!memcmp(delays,response.payload,sizeof(delays)));
    stub_cap_reset();feed(L2,CMD_SET_GAMEPAD_DELAYS,124,1,delays,sizeof(delays)-1);CHECK(last_reply(RESP_NAK,&response));
    puts("PASS API13 per-key delay table readback/SEQ, all eight invalid fields and no partial writes");
}
static void gamepad_controls_extension(void){
    proto_frame_t response;uint8_t controls[GP_CONTROLS_BYTES]={5,0x3a,GP_INPUT_MOUSE_LEFT+3};reset_all();
    stub_cap_reset();feed(L2,CMD_SET_GAMEPAD_CONTROLS,100,1,controls,sizeof(controls));CHECK(last_reply(RESP_ACK,&response));
    stub_cap_reset();feed(L2,CMD_GET_GAMEPAD_CONTROLS,101,1,NULL,0);CHECK(last_reply(RESP_GAMEPAD_CONTROLS,&response));
    CHECK_EQ(response.len,GP_CONTROLS_BYTES+1);CHECK_EQ(response.payload[GP_CONTROLS_BYTES],101);CHECK(!memcmp(controls,response.payload,sizeof(controls)));
    for(unsigned i=0;i<GP_CONTROLS_BYTES;i++){uint8_t saved=controls[i];controls[i]=1;stub_cap_reset();feed(L2,CMD_SET_GAMEPAD_CONTROLS,102,1,controls,sizeof(controls));CHECK(last_reply(RESP_NAK,&response));controls[i]=saved;}
    stub_cap_reset();feed(L2,CMD_SET_GAMEPAD_CONTROLS,103,1,controls,sizeof(controls)-1);CHECK(last_reply(RESP_NAK,&response));
    stub_cap_reset();feed(L2,CMD_GET_GAMEPAD_CONTROLS,104,1,NULL,0);CHECK(last_reply(RESP_GAMEPAD_CONTROLS,&response));CHECK(!memcmp(controls,response.payload,sizeof(controls)));
    puts("PASS API14 controls ACK/readback/SEQ, invalid fields, short payload and failed-write preservation");
}
static void gamepad_input_extension(void){
    proto_frame_t response;uint8_t inputs[GP_INPUT_EXTENSION_BYTES]={0x35,GP_INPUT_MOUSE_LEFT+3},real[20]={0};inputs[GP_EXTRA_SWITCH_COUNT]=1;
    reset_all();stub_cap_reset();feed(L2,CMD_SET_GAMEPAD_INPUTS,111,1,inputs,sizeof(inputs));CHECK(last_reply(RESP_ACK,&response));
    stub_cap_reset();feed(L2,CMD_GET_GAMEPAD_INPUTS,112,1,NULL,0);CHECK(last_reply(RESP_GAMEPAD_INPUTS,&response));
    CHECK_EQ(response.len,GP_INPUT_EXTENSION_BYTES+1);CHECK_EQ(response.payload[GP_INPUT_EXTENSION_BYTES],112);CHECK(!memcmp(inputs,response.payload,sizeof(inputs)));
    inputs[GP_EXTRA_SWITCH_COUNT]=3;stub_cap_reset();feed(L2,CMD_SET_GAMEPAD_INPUTS,113,1,inputs,sizeof(inputs));CHECK(last_reply(RESP_NAK,&response));
    stub_cap_reset();feed(L2,CMD_SET_GAMEPAD_INPUTS,114,1,inputs,sizeof(inputs)-1);CHECK(last_reply(RESP_NAK,&response));
    g_cfg.sub_async=1;real[1]=20;real[3]=0x10;real[4]=128;state_real_set_gamepad(real);stub_cap_reset();dispatch_task();
    CHECK(last_reply(ASYNC_GAMEPAD,&response));CHECK_EQ(response.len,4);CHECK_EQ(response.payload[1],0x10);CHECK_EQ(response.payload[2],128);
    puts("PASS: API11 alternate switches/input policy ACK/readback/sequence, malformed writes and raw physical gamepad push");
}

int main(void)
{
    printf("=== dispatch.c / link.c · 单元测试 ===\n");

    t0_link_lifecycle();
    t1_dual_protocol_identical();
    t2_ack_free();
    t3_command_mapping();
    t4_mask_end_to_end();
    t5_watchdog();
    t6_config_and_query();
    t7_stream_boundaries();
    t8_validation_and_mask_numbers();
    t9_raw_modifiers_and_unsupported_clone();
    t10_extended_command_rejection();
    t11_local_identity_event();
    t12_baud_switch();
    t13_baud_trial();
    gamepad_input_extension();gamepad_delay_extension();gamepad_per_key_delays();gamepad_controls_extension();
    {
        uint8_t config[GP_CONFIG_BYTES],wire[GP_WIRE_BYTES],decoded[GP_CONFIG_BYTES],mode=MODE_GAMEPAD,extended=2;proto_frame_t response;
        reset_all();gp_defaults(config);config[GP_MOUSE_SMOOTH]=0;config[GP_GAIN_LO]=201;
        feed(L2,CMD_SET_GAMEPAD,80,1,config,GP_BASE_BYTES);
        CHECK(last_reply(RESP_ACK,&response));stub_cap_reset();
        feed(L2,CMD_GET_GAMEPAD,81,0,NULL,0);
        CHECK(last_reply(RESP_GAMEPAD,&response));CHECK_EQ(response.len,GP_BASE_BYTES+1);
        CHECK(!memcmp(response.payload,config,GP_BASE_BYTES));CHECK_EQ(response.payload[GP_BASE_BYTES],81);
        stub_cap_reset();config[44]^=1;feed(L2,CMD_SET_GAMEPAD,82,1,config,GP_BASE_BYTES);
        CHECK(last_reply(RESP_NAK,&response));CHECK_EQ(response.payload[1],NAK_BAD_PARAM);
        config[44]^=1;config[gp_second_offset(12)]=0x09;config[GP_RETURN_MS]=255;gp_response_get(config,0,config+GP_SWITCHED_RESPONSE);gp_encode(config,wire,1);
        stub_cap_reset();feed(L2,CMD_SET_GAMEPAD,84,1,wire,GP_WIRE_BYTES);CHECK(last_reply(RESP_ACK,&response));
        stub_cap_reset();feed(L2,CMD_GET_GAMEPAD,85,0,&extended,1);CHECK(last_reply(RESP_GAMEPAD,&response));CHECK_EQ(response.len,GP_WIRE_BYTES+1);
        CHECK_EQ(response.payload[GP_WIRE_BYTES],85);CHECK(gp_decode(response.payload,GP_WIRE_BYTES,decoded));CHECK(!memcmp(decoded,config,sizeof(config)));
        stub_cap_reset();feed(L2,CMD_SET_MODE,83,1,&mode,1);dispatch_task();
        CHECK(last_reply(RESP_ACK,&response));CHECK_EQ(dev_hid_get_mode(),MODE_GAMEPAD);
        stub_cap_reset();g_cfg.sub_async=1;dispatch_task();CHECK(last_reply(ASYNC_EVENT,&response));CHECK_EQ(response.payload[0],EVT_GAMEPAD_LAYOUT);CHECK_EQ(response.payload[1],1);
        stub_cap_reset();dev_hid_set_mode(MODE_PERF);dispatch_task();CHECK(last_reply(ASYNC_EVENT,&response));CHECK_EQ(response.payload[0],EVT_GAMEPAD_LAYOUT);CHECK_EQ(response.payload[1],0);
        puts("PASS: gamepad configuration ACK/readback/sequence, catalog mismatch rejection and third mode accepted");
        {uint8_t bank[GP_RESPONSE_BYTES];gp_response_get(config,0,bank);bank[GPR_DEADZONE]=0;gp_response_set_parameter(bank,GPR_GAIN,900);
         stub_cap_reset();feed(L2,CMD_SET_GAMEPAD_RESPONSE,90,1,bank,sizeof(bank));CHECK(last_reply(RESP_ACK,&response));
         stub_cap_reset();feed(L2,CMD_GET_GAMEPAD_RESPONSE,91,0,NULL,0);CHECK(last_reply(RESP_GAMEPAD_RESPONSE,&response));
         CHECK_EQ(response.len,GP_RESPONSE_BYTES+1);CHECK_EQ(response.payload[GP_RESPONSE_BYTES],91);CHECK(!memcmp(bank,response.payload,GP_RESPONSE_BYTES));
         bank[GPR_DEADZONE]=101;stub_cap_reset();feed(L2,CMD_SET_GAMEPAD_RESPONSE,92,1,bank,sizeof(bank));CHECK(last_reply(RESP_NAK,&response));
         stub_cap_reset();feed(L2,CMD_SET_GAMEPAD_RESPONSE,93,1,bank,GP_RESPONSE_BYTES-1);CHECK(last_reply(RESP_NAK,&response));
         stub_cap_reset();feed(L2,CMD_GET_GAMEPAD_RESPONSE,94,0,NULL,0);CHECK(last_reply(RESP_GAMEPAD_RESPONSE,&response));CHECK_EQ(response.payload[GPR_DEADZONE],0);}
        puts("PASS: API10 switched response dispatch, exact payload lengths, bounds, sequence echo and rejected-write preservation");
    }
    {
        uint8_t net[14]={192,168,31,200,192,168,31,1,255,255,255,0,0xe3,0x45};
        proto_frame_t response;
        reset_all();stub_network_reset();stub_cap_reset();
        feed(L2,CMD_GET_NETWORK,73,0,NULL,0);
        CHECK(last_reply(RESP_NETWORK,&response));CHECK_EQ(response.len,17);CHECK_EQ(response.payload[0],1);
        CHECK_EQ(response.payload[1],192);CHECK_EQ(response.payload[4],2);CHECK_EQ(response.payload[15],3);CHECK_EQ(response.payload[16],73);
        feed(L2,CMD_SET_NET,74,1,net,sizeof(net));
        CHECK_EQ(stub_network_calls(),0); // Deferred until the main loop.
        feed(L2,CMD_SAVE_CONFIG,75,1,NULL,0);dispatch_task();
        CHECK_EQ(stub_network_calls(),1);CHECK_EQ(stub_network_saves(),1);CHECK_EQ(stub_network_saved_port(),17891);
        stub_cap_reset();feed(L2,CMD_GET_NETWORK,76,0,NULL,0);
        CHECK(last_reply(RESP_NETWORK,&response));CHECK(!memcmp(response.payload+1,net,12));
        CHECK_EQ(proto_get_u16(response.payload+13),17891);CHECK_EQ(response.payload[16],76);
        net[3]=255;stub_cap_reset();feed(L2,CMD_SET_NET,77,1,net,sizeof(net));dispatch_task();
        CHECK(last_reply(RESP_NAK,&response));CHECK_EQ(response.payload[1],NAK_BAD_PARAM);CHECK_EQ(stub_network_calls(),1);
        net[3]=200;net[5]=169;stub_cap_reset();feed(L2,CMD_SET_NET,78,1,net,sizeof(net));dispatch_task();
        CHECK(last_reply(RESP_NAK,&response));CHECK_EQ(response.payload[1],NAK_BAD_PARAM);CHECK_EQ(stub_network_calls(),1);
        puts("PASS: network schema/echo/current readback, invalid network rejected, coalesced network update is applied before Flash save");
    }
    {
        proto_frame_t response;
        reset_all();runtime_perf_init(200000000u);runtime_perf_idle(123);runtime_perf_tx(71);
        stub_cap_reset();feed(L2,CMD_GET_PERF,77,0,NULL,0);
        CHECK(stub_cap_get(0,&response));CHECK_EQ(response.cmd,RESP_PERF);CHECK_EQ(response.len,53);
        CHECK_EQ(proto_get_u32(response.payload),1);CHECK_EQ(proto_get_u32(response.payload+4),200000000u);
        CHECK_EQ(proto_get_u32(response.payload+12),123);CHECK_EQ(response.payload[52],77);
    }
    {
        uint8_t held[7]={0,4,5,6,7,8,9},single[2]={10,1};
        proto_frame_t response;
        reset_all();feed(L2,CMD_KEY_ABS,0,0,held,7);stub_cap_reset();
        feed(L2,CMD_KEY_SINGLE,45,1,single,2);
        CHECK(stub_cap_get(0,&response));CHECK_EQ(response.cmd,RESP_NAK);
        CHECK_EQ(response.payload[1],NAK_BUSY);
        CHECK_EQ(g_inj.kbd_keys[5],9);
    }

    printf("\n通过 %d 项，失败 %d 项  —— %s\n",
           g_pass, g_fail, (g_fail == 0) ? "\033[32m全部通过\033[0m"
                                         : "\033[31m有失败\033[0m");
    return (g_fail == 0) ? 0 : 1;
}
