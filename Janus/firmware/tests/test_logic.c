/**
 * @file    test_logic.c
 * @brief   ★ 纯逻辑模块的主机侧单元测试
 *
 * 覆盖对象：
 *   · proto.c  —— 帧解析器（魔数同步、CRC、边界）
 *   · state.c  —— ★★ 架构核心：R1/R2/R3 三条不可违背的规则
 *
 * 为什么要在主机上测：
 *   这两块是**行为正确性**的根。R1/R2 做错的后果（自动瞄准被自己的屏蔽命令
 *   干掉 / 解除屏蔽瞬间鼠标瞬跳）在实机上极难复现和定位，而它们完全是纯逻辑，
 *   不需要任何硬件就能验证。
 *
 * 编译运行：
 *   cc -std=c11 -Wall -Wextra -IUser -Itests/stubs tests/test_logic.c \
 *      User/proto.c User/state.c -o /tmp/t && /tmp/t
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "proto.h"
#include "state.h"

/* ============================ 测试框架 ============================ */

static int g_pass, g_fail;
static const char *g_case;

#define CASE(name) do { g_case = (name); printf("  [%s]\n", g_case); } while (0)

#define CHECK(cond) do {                                                    \
        if (cond) { g_pass++; }                                             \
        else {                                                              \
            g_fail++;                                                       \
            printf("    \033[31mFAIL\033[0m %s:%d  %s\n",                   \
                   __FILE__, __LINE__, #cond);                              \
        }                                                                   \
    } while (0)

#define CHECK_EQ(a, b) do {                                                 \
        long _a = (long)(a), _b = (long)(b);                                \
        if (_a == _b) { g_pass++; }                                         \
        else {                                                              \
            g_fail++;                                                       \
            printf("    \033[31mFAIL\033[0m %s:%d  %s=%ld 期望 %s=%ld\n",   \
                   __FILE__, __LINE__, #a, _a, #b, _b);                     \
        }                                                                   \
    } while (0)

/* ============================ proto.c ============================ */

static void test_proto(void)
{
    proto_rx_t   rx;
    proto_frame_t f;
    uint8_t      buf[PROTO_MAX_FRAME];
    uint16_t     n;

    printf("\n== proto.c ==\n");

    /* ---- 1. CRC16/MODBUS 已知向量 ----
     * "123456789" 的 CRC-16/MODBUS 标准值是 0x4B37 */
    CASE("CRC16/MODBUS 标准向量");
    {
        const uint8_t v[] = "123456789";
        CHECK_EQ(proto_crc16(v, 9), 0x4B37);
    }

    /* ---- 2. 组帧/解帧往返 ---- */
    CASE("组帧 → 解析 往返一致");
    {
        uint8_t pl[4] = {0x05, 0x00, 0xFD, 0xFF};       /* dx=5 dy=-3 */
        memset(&rx, 0, sizeof(rx));
        n = proto_build(buf, CMD_MOVE, 0x07, 0, pl, 4);
        CHECK_EQ(n, 11);                                 /* 4 + 7 */
        CHECK_EQ(buf[0], 0xA5);
        CHECK_EQ(buf[1], 0x5C);
        CHECK_EQ(buf[2], 4);
        CHECK_EQ(buf[3], 0x07);
        CHECK_EQ(buf[4], CMD_MOVE);

        CHECK_EQ(proto_rx_feed(&rx, buf, n, &f), 1);
        CHECK_EQ(f.cmd, CMD_MOVE);
        CHECK_EQ(f.len, 4);
        CHECK_EQ(f.payload[0], 0x05);
        CHECK_EQ(proto_get_i16(&f.payload[2]), -3);
        CHECK_EQ(f.seq, 0x07);
    }

    /* ---- 3. ACK_REQ 位 ---- */
    CASE("SEQ bit7 = ACK 请求位");
    {
        uint8_t pl[4] = {0, 0, 0, 0};
        n = proto_build(buf, CMD_MOVE, 0x03, 1, pl, 4);
        CHECK_EQ(buf[3], 0x83);                          /* bit7 置位 + seq 3 */
        memset(&rx, 0, sizeof(rx));
        CHECK_EQ(proto_rx_feed(&rx, buf, n, &f), 1);
        CHECK_EQ(f.seq & PROTO_SEQ_ACK_REQ, PROTO_SEQ_ACK_REQ);
        CHECK_EQ(f.seq & PROTO_SEQ_MASK, 3);
    }

    /* ---- 4. 噪声前缀自动重新同步（日志文本混在流里）---- */
    CASE("噪声前缀 → 能重新同步到魔数");
    {
        const char *junk = "#uart2 up 6000000bps\r\n";
        uint8_t pl[2] = {1, 1};
        uint16_t m;

        memset(&rx, 0, sizeof(rx));
        CHECK_EQ(proto_rx_feed(&rx, (const uint8_t *)junk,
                               (uint16_t)strlen(junk), &f), 0);
        m = proto_build(buf, CMD_MASK_AXIS, 0, 0, pl, 2);
        CHECK_EQ(proto_rx_feed(&rx, buf, m, &f), 1);
        CHECK_EQ(f.cmd, CMD_MASK_AXIS);
    }

    /* ---- 5. CRC 错误被拒，且解析器能恢复 ---- */
    CASE("CRC 错帧被拒 + 后续帧仍能解析");
    {
        uint8_t pl[2] = {0, 1};
        uint16_t m;
        memset(&rx, 0, sizeof(rx));
        m = proto_build(buf, CMD_MASK_AXIS, 0, 0, pl, 2);
        buf[m - 1] ^= 0xFF;                              /* 破坏 CRC 高字节 */
        CHECK_EQ(proto_rx_feed(&rx, buf, m, &f), 0);
        CHECK_EQ(rx.crc_err, 1);

        /* 紧接着来一帧好的，必须能出 */
        m = proto_build(buf, CMD_PANIC, 0, 0, NULL, 0);
        CHECK_EQ(proto_rx_feed(&rx, buf, m, &f), 1);
        CHECK_EQ(f.cmd, CMD_PANIC);
    }

    /* ---- 6. 逐字节喂入（模拟最坏分片）---- */
    CASE("逐字节喂入");
    {
        uint8_t pl[7] = {0x00, 0x04, 0, 0, 0, 0, 0};
        uint16_t m = proto_build(buf, CMD_KEY_ABS, 0, 0, pl, 7);
        uint16_t i;
        int got = 0;
        memset(&rx, 0, sizeof(rx));
        for (i = 0; i < m; i++)
        {
            got += proto_rx_feed(&rx, &buf[i], 1, &f);
        }
        CHECK_EQ(got, 1);
        CHECK_EQ(f.cmd, CMD_KEY_ABS);
        CHECK_EQ(f.len, 7);
    }

    /* ---- 7. 非法 LEN 被拒（不会越界，不会死锁）---- */
    CASE("超长 LEN 被拒且不死锁");
    {
        uint8_t bad[8];
        memset(&rx, 0, sizeof(rx));
        bad[0] = 0xA5; bad[1] = 0x5C; bad[2] = 0xFF;     /* LEN=255 > 64 */
        bad[3] = 0; bad[4] = CMD_MOVE; bad[5] = bad[6] = bad[7] = 0;
        CHECK_EQ(proto_rx_feed(&rx, bad, 8, &f), 0);
        /* 之后再喂好帧仍能出 */
        {
            uint16_t m = proto_build(buf, CMD_PANIC, 0, 0, NULL, 0);
            CHECK_EQ(proto_rx_feed(&rx, buf, m, &f), 1);
        }
    }
}

static void test_proto_drain(void)
{
    proto_rx_t rx;
    proto_frame_t parsed;
    uint8_t wire[PROTO_MAX_FRAME * 2];
    uint16_t length;
    memset(&rx, 0, sizeof(rx));
    CASE("Buffered second frame drains with zero new bytes");
    length = proto_build(wire, CMD_GET_VERSION, 1u, 0u, NULL, 0u);
    length += proto_build(wire + length, CMD_GET_STATS, 2u, 0u, NULL, 0u);
    CHECK_EQ(proto_rx_feed(&rx, wire, length, &parsed), 1);
    CHECK_EQ(parsed.cmd, CMD_GET_VERSION);
    CHECK_EQ(proto_rx_feed(&rx, NULL, 0u, &parsed), 1);
    CHECK_EQ(parsed.cmd, CMD_GET_STATS);
    CHECK_EQ(proto_rx_feed(&rx, NULL, 0u, &parsed), 0);
}

/* ============================ state.c ============================ */

static state_out_t g_out;

static void pump(void)
{
    memset(&g_out, 0, sizeof(g_out));
    state_take_output(&g_out, state_now_ms());
}

/** 推进 n 毫秒 */
static void advance_ms(uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) { state_tick_1ms(); }
}

static uint8_t has_key(const state_out_t *o, uint8_t k)
{
    uint8_t i;
    for (i = 0; i < 6; i++) { if (o->kbd_keys[i] == k) { return 1; } }
    return 0;
}

static void test_r1_mask_only_real(void)
{
    uint8_t keys[6] = {0};

    printf("\n== state.c · R1 屏蔽只作用于真实输入 ==\n");

    /* ---- 鼠标按键 ---- */
    CASE("R1-鼠标：屏蔽左键后，真实左键被挡、注入左键照发");
    {
        state_init();
        state_real_set_buttons(BTN_L);
        pump();
        CHECK_EQ(g_out.btn_mask, BTN_L);                 /* 未屏蔽时真实能过 */

        state_mask_set_button(1, 1);                     /* 屏蔽左键 */
        pump();
        CHECK_EQ(g_out.btn_mask, 0);                     /* 真实被挡 */

        state_inj_set_buttons(BTN_L);                    /* 注入左键 */
        pump();
        CHECK_EQ(g_out.btn_mask, BTN_L);                 /* ★ 注入不被屏蔽 */
    }

    /* ---- 键盘整体屏蔽 ---- */
    CASE("R1-键盘：屏蔽真实键盘后，注入键盘照发");
    {
        state_init();
        keys[0] = 0x04;                                  /* 'A' */
        state_real_set_keyboard(0, keys);
        pump();
        CHECK(has_key(&g_out, 0x04));

        state_mask_set_keyboard_all(1000);
        pump();
        CHECK_EQ(has_key(&g_out, 0x04), 0);              /* 真实被挡 */

        state_inj_tap(0, 0x05, 100);                     /* 注入 'B' */
        pump();
        CHECK(has_key(&g_out, 0x05));                    /* ★ 注入不被屏蔽 */
    }

    /* ---- 单键屏蔽 ---- */
    CASE("R1-单键：屏蔽 'A' 不影响 'B'，也不影响注入");
    {
        state_init();
        keys[0] = 0x04;                                  /* A */
        keys[1] = 0x05;                                  /* B */
        state_real_set_keyboard(0, keys);
        state_mask_set_key(0x04, 1);
        pump();
        CHECK_EQ(has_key(&g_out, 0x04), 0);              /* A 被挡 */
        CHECK(has_key(&g_out, 0x05));                    /* B 通过 */
    }

    /* ---- ★ 按键号 → 位 的映射（2026-10-15 修复的"屏蔽错键"） ----
     * 修复前 state_mask_set_button() 把入参当位掩码直接用，3/5 号会屏蔽错键：
     *   3 → 挡 左|右；4 → 挡 中键；5 → 挡 左|中
     * 而当时唯一的用例只测了 1 号（1 号在两种解释下恰好相同），所以全绿。 */
    CASE("屏蔽中键(3)：只挡中键，左右键必须照常透传");
    {
        state_init();
        state_mask_set_button(3, 1);                     /* 3 = 中键 */
        CHECK_EQ(g_mask.btn_mask, BTN_M);
        state_real_set_buttons(BTN_L | BTN_R | BTN_M);
        pump();
        CHECK_EQ(g_out.btn_mask, BTN_L | BTN_R);         /* 中键被挡，左右没被误挡 */
    }

    CASE("屏蔽侧键 4 / 5：各自只挡自己那一位");
    {
        state_init();
        state_mask_set_button(4, 1);                     /* 4 = 侧键1 */
        CHECK_EQ(g_mask.btn_mask, BTN_S1);
        state_mask_set_button(5, 1);                     /* 5 = 侧键2 */
        CHECK_EQ(g_mask.btn_mask, BTN_S1 | BTN_S2);
        state_real_set_buttons(BTN_L | BTN_R | BTN_M | BTN_S1 | BTN_S2);
        pump();
        CHECK_EQ(g_out.btn_mask, BTN_L | BTN_R | BTN_M); /* 只剩前三个 */
    }

    CASE("★ 单键屏蔽要覆盖修饰键（0xE0..0xE7 ↔ mod 的 bit0..7）");
    {
        state_init();
        keys[0] = 0x04;                                  /* A */
        state_real_set_keyboard(0x01u /* 左 Ctrl */, keys);
        pump();
        CHECK_EQ(g_out.kbd_mod, 0x01u);                  /* 未屏蔽时照常透传 */
        CHECK(has_key(&g_out, 0x04));

        state_mask_set_key(0xE0u /* 左 Ctrl */, 1u);
        pump();
        CHECK_EQ(g_out.kbd_mod, 0u);                     /* ★ 修饰键被挡住 */
        CHECK(has_key(&g_out, 0x04));                    /* ★ 其他键不受影响 */

        /* 只挡左 Ctrl，不该把右 Ctrl 也挡了 */
        state_init();
        state_real_set_keyboard(0x10u /* 右 Ctrl = bit4 */, keys);
        state_mask_set_key(0xE0u, 1u);
        pump();
        CHECK_EQ(g_out.kbd_mod, 0x10u);

        /* 注入的修饰键永不被屏蔽（R1） */
        state_init();
        state_mask_set_key(0xE0u, 1u);
        state_inj_tap(0x01u, 0x04u, 100u);               /* 注入 左Ctrl+A */
        pump();
        CHECK_EQ(g_out.kbd_mod, 0x01u);
        CHECK(has_key(&g_out, 0x04));
    }

    CASE("★ 方向性轴屏蔽：只挡一个方向（X+ / X- / Y+ / Y-）");
    {
        /* 只挡 X+：真实向右被吃掉，向左照常；注入永不受影响（R1） */
        state_init();
        state_mask_set_axis_dir(2u /* X+ */, 1u);
        state_real_add_move(10, 0, 0);
        pump();
        CHECK_EQ(g_out.dx, 0);                 /* 向右被挡 */
        state_real_add_move(-7, 0, 0);
        pump();
        CHECK_EQ(g_out.dx, -7);                /* 向左照常 */

        state_inj_add_move(20, 0);             /* 注入的向右 */
        pump();
        CHECK_EQ(g_out.dx, 20);                /* ★ 注入不被方向屏蔽挡住 */

        /* 只挡 Y- */
        state_init();
        state_mask_set_axis_dir(5u /* Y- */, 1u);
        state_real_add_move(0, -9, 0);
        pump();
        CHECK_EQ(g_out.dy, 0);
        state_real_add_move(0, 6, 0);
        pump();
        CHECK_EQ(g_out.dy, 6);

        /* 打开方向屏蔽时必须清掉该方向**已积压**的真实位移（否则解除瞬间一次吐出） */
        state_init();
        state_real_add_move(15, 0, 0);
        state_mask_set_axis_dir(2u, 1u);
        state_mask_set_axis_dir(2u, 0u);
        pump();
        CHECK_EQ(g_out.dx, 0);                 /* 那 15 已经被清掉 */

        /* 非法方向号必须被忽略（不越界、不改状态） */
        state_init();
        state_mask_set_axis_dir(0u, 1u);
        state_mask_set_axis_dir(9u, 1u);
        state_real_add_move(4, 0, 0);
        pump();
        CHECK_EQ(g_out.dx, 4);
    }

    CASE("★ 滚轮也能屏蔽（原来完全不可屏蔽）：整轴 + 方向");
    {
        /* 整轴屏蔽滚轮 */
        state_init();
        state_mask_set_axis(2u /* 滚轮 */, 1u);
        state_real_add_move(0, 0, 3);
        pump();
        CHECK_EQ(g_out.wheel, 0);
        state_mask_set_axis(2u, 0u);
        state_real_add_move(0, 0, 3);
        pump();
        CHECK_EQ(g_out.wheel, 3);

        /* 只挡"向下滚"（W-）：向上照常，注入永不受影响 */
        state_init();
        state_mask_set_axis_dir(7u /* W- */, 1u);
        state_real_add_move(0, 0, -4);
        pump();
        CHECK_EQ(g_out.wheel, 0);
        state_real_add_move(0, 0, 5);
        pump();
        CHECK_EQ(g_out.wheel, 5);
        state_inj_add_wheel(-6);
        pump();
        CHECK_EQ(g_out.wheel, -6);          /* ★ 注入的向下滚动不被挡 */

        /* 开启方向屏蔽时清掉该方向已积压的真实滚轮 */
        state_init();
        state_real_add_move(0, 0, -9);
        state_mask_set_axis_dir(7u, 1u);
        state_mask_set_axis_dir(7u, 0u);
        pump();
        CHECK_EQ(g_out.wheel, 0);

        /* 非法轴号忽略 */
        state_init();
        state_mask_set_axis(9u, 1u);
        state_real_add_move(1, 1, 0);
        pump();
        CHECK_EQ(g_out.dx, 1);
    }

    CASE("★ 三态查询：这个键到底是谁按的（真实/注入/两者）");
    {
        state_init();
        CHECK_EQ(state_button_source(1u), 0u);
        state_real_set_buttons(0x01u);          /* 你的手按住左键 */
        CHECK_EQ(state_button_source(1u), 1u);
        state_inj_set_buttons(0x01u);           /* 程序也按住 */
        CHECK_EQ(state_button_source(1u), 3u);
        state_inj_set_buttons(0x02u);           /* 右键只有注入 */
        CHECK_EQ(state_button_source(2u), 2u);
        CHECK_EQ(state_button_source(9u), 0u);  /* 非法按键号 */

        /* 键盘：6 个键槽与修饰位都要能分辨 */
        state_init();
        memset(keys, 0, 6);                      /* ★ 共享缓冲：先清干净 */
        keys[0] = 0x04;                          /* 真键盘 A */
        state_real_set_keyboard(0x02u /* 左 Shift */, keys);
        CHECK_EQ(state_key_source(0x04u), 1u);
        CHECK_EQ(state_key_source(0xE1u), 1u);   /* 左 Shift */
        CHECK_EQ(state_key_source(0x05u), 0u);   /* 没按的键 */
        state_inj_tap(0x01u /* 左 Ctrl */, 0x05u, 100u);
        CHECK_EQ(state_key_source(0x05u), 2u);   /* 注入的 B */
        CHECK_EQ(state_key_source(0xE0u), 2u);   /* 注入的左 Ctrl */
        CHECK_EQ(state_key_source(0xE1u), 1u);   /* 真实左 Shift 仍是"真实" */
    }

    CASE("★ 点击调度 / 连发 / 静默点击（都在 1ms 节拍里推进）");
    {
        /* 连点 3 次：每次按住 5ms、间隔 5ms
         * ★ 调度/连发/静默点击都在 **1ms 节拍**里推进，所以这里必须走 tick。 */
        state_init();
        state_inj_click_sched(1u, 3u, 5u, 5u);
        {
            int i, presses = 0, releases = 0, was = 0;
            for (i = 0; i < 80; i++)
            {
                state_tick_1ms();
                pump();
                if (g_out.btn_mask & 0x01u) { if (was == 0) { presses++; } was = 1; }
                else { was = 0; releases = 1; }
            }
            CHECK_EQ(presses, 3);                /* ★ 正好三次按下 */
            CHECK(releases == 1);
            CHECK((g_out.btn_mask & 0x01u) == 0u);   /* 结束后必须是松开的 */
        }

        /* 连发：每 4ms 翻转一次，80ms 内应有多次按下 */
        state_init();
        state_inj_turbo(1u, 4u);
        {
            int i, presses = 0, was = 0;
            for (i = 0; i < 80; i++)
            {
                state_tick_1ms();
                pump();
                if (g_out.btn_mask & 0x01u) { if (was == 0) { presses++; } was = 1; }
                else { was = 0; }
            }
            CHECK(presses >= 5);                 /* 80/8 ≈ 10 次 */
        }
        state_inj_turbo(1u, 0u);                 /* 关掉 */

        /* 静默点击：移出去 → 点一下 → 移回（净位移必须回到 0） */
        state_init();
        state_inj_silent_click(30, 0, 1u, 5u);
        {
            int i; int32_t sum = 0; int clicked = 0;
            for (i = 0; i < 60; i++)
            {
                state_tick_1ms();
                pump();
                sum += g_out.dx;
                if (g_out.btn_mask & 0x01u) { clicked = 1; }
            }
            CHECK(clicked == 1);                 /* 中间确实点了一下 */
            CHECK_EQ(sum, 0);                    /* ★ 净位移为 0（移回原位） */
        }
    }

    CASE("★ 连发关闭必须松开按键（否则注入键被永久按住）");
    {
        int i;
        state_init();
        state_inj_turbo(1u, 4u);
        for (i = 0; i < 6; i++) { state_tick_1ms(); }   /* 让它走到"按下"那一拍 */
        pump();
        CHECK((g_out.btn_mask & 0x01u) != 0u);          /* 连发确实按下了 */
        state_inj_turbo(1u, 0u);                        /* ★ 关掉 */
        pump();
        CHECK_EQ(g_out.btn_mask & 0x01u, 0u);           /* ★ 必须立刻松开，不能等 5 秒保护 */
    }

    CASE("★ 长按调度 / 连发 不被卡键保护提前松开（固件自己管松开）");
    {
        int i;
        /* 调度一次"按住 8 秒"的点击：卡键保护是 5 秒，绝对不能把它提前松开 */
        state_init();
        state_inj_click_sched(1u, 1u, 8000u, 0u);
        for (i = 0; i < 6000; i++) { state_tick_1ms(); }
        pump();
        CHECK((g_out.btn_mask & 0x01u) != 0u);      /* 6 秒时还按着（保护不该动手） */
        CHECK_EQ(state_inj_guard_trips(), 0u);       /* 也不该记成"保护触发" */
        for (i = 0; i < 2500; i++) { state_tick_1ms(); }
        pump();
        CHECK_EQ(g_out.btn_mask & 0x01u, 0u);        /* 8 秒后由调度自己松开 */
    }

    CASE("★ 静默点击被打断：位移必须累计（净位移始终为 0）");
    {
        int i; int32_t sum = 0;
        state_init();
        state_inj_silent_click(30, 0, 1u, 5u);
        for (i = 0; i < 3; i++) { state_tick_1ms(); pump(); sum += g_out.dx; }
        state_inj_silent_click(20, 0, 1u, 5u);          /* ★ 飞行中再来一次 */
        for (i = 0; i < 80; i++) { state_tick_1ms(); pump(); sum += g_out.dx; }
        CHECK_EQ(sum, 0);                               /* ★ 净位移 0：不会把光标留在别处 */
        CHECK(g_inj.silent_phase == 0u);                /* 状态机走完了 */
        CHECK_EQ(g_inj.btn_mask & 0x01u, 0u);           /* 按键也松开了 */
    }

    CASE("★ 静默点击与连点调度互不干扰（各用各的按键位）");
    {
        int i;
        state_init();
        state_inj_click_sched(2u /* 右键 */, 3u, 5u, 5u);
        state_inj_silent_click(10, 0, 1u /* 左键 */, 3u);
        for (i = 0; i < 40; i++) { state_tick_1ms(); }
        pump();
        /* 两者都结束后，注入按键必须全部松开（不能互相把对方的位留下） */
        CHECK_EQ(g_inj.btn_mask & 0x03u, 0u);
    }

    CASE("★ 停火（panic）必须把新增的自动化也清掉");
    {
        int i;
        /* 连点调度进行中 → 停火 → 之后按键不能再自己按回去 */
        state_init();
        state_inj_click_sched(1u, 5u, 10u, 10u);
        for (i = 0; i < 15; i++) { state_tick_1ms(); }
        CHECK_EQ(g_inj.has_sched, 1u);               /* 前提：确实还在调度中 */
        state_inj_panic();
        pump();
        CHECK_EQ(g_out.btn_mask & 0x01u, 0u);
        CHECK_EQ(g_inj.has_sched, 0u);               /* ★ 停火把调度取消掉了 */
        /* ★ 真正能区分的判据：接下来一整个"上一轮调度会按下"的窗口里不许再按下。
         *   （只看 100 拍后的末态是不够的：调度自己跑完也会是松开状态。） */
        {
            int pressed_after_panic = 0;
            for (i = 0; i < 25; i++)
            {
                state_tick_1ms();
                pump();
                if (g_out.btn_mask & 0x01u) { pressed_after_panic = 1; }
            }
            CHECK_EQ(pressed_after_panic, 0);        /* ★ 没有"复活" */
        }

        /* 连发进行中 → 停火 → 之后不能再翻转 */
        state_init();
        state_inj_turbo(2u, 4u);
        for (i = 0; i < 10; i++) { state_tick_1ms(); }
        state_inj_panic();
        for (i = 0; i < 40; i++) { state_tick_1ms(); }
        pump();
        CHECK_EQ(g_out.btn_mask & 0x02u, 0u);

        /* 静默点击进行中 → 停火 → 之后不能凭空反向移动（净漂移） */
        state_init();
        state_inj_silent_click(40, 0, 1u, 5u);
        for (i = 0; i < 2; i++) { state_tick_1ms(); pump(); }
        state_inj_panic();
        {
            int32_t sum = 0;
            for (i = 0; i < 60; i++) { state_tick_1ms(); pump(); sum += g_out.dx; }
            CHECK_EQ(sum, 0);                        /* ★ 停火后不再有位移 */
        }

        /* 取消待发位移（CANCEL_MOVE）也要取消静默点击的移回段 */
        state_init();
        state_inj_silent_click(25, 0, 1u, 5u);
        state_tick_1ms(); pump();                    /* 先把它移出去 */
        state_inj_cancel_move();
        {
            int32_t sum = 0;
            for (i = 0; i < 60; i++) { state_tick_1ms(); pump(); sum += g_out.dx; }
            CHECK_EQ(sum, 0);                        /* ★ 不会凭空反向移动 -25 */
        }
    }

    CASE("★ 绝对态命令不能覆盖固件自管的按键位");
    {
        int i;
        state_init();
        state_inj_turbo(1u, 4u);
        for (i = 0; i < 6; i++) { state_tick_1ms(); }

        /* 让连发停在"按下"那一拍，记下它占用的位 */
        {
            int guard = 0;
            while ((g_inj.btn_mask & 0x01u) == 0u && guard < 20) { state_tick_1ms(); guard++; }
            CHECK_EQ(g_inj.btn_mask & 0x01u, 0x01u);     /* 前提：连发正按着左键 */

            /* 外面发一个"只按右键"的绝对态：**左键（连发占用）不能被清掉** */
            state_inj_set_buttons(0x02u);
            pump();
            CHECK_EQ(g_out.btn_mask & 0x01u, 0x01u);     /* ★ 连发的左键还在 */
            CHECK_EQ(g_out.btn_mask & 0x02u, 0x02u);     /* 右键也生效了 */
        }
    }

    CASE("★ 多键点按必须自己松开（不能靠 2 秒卡键保护兜底）");
    {
        uint8_t three[3] = { 0x04u, 0x05u, 0x06u };
        int i;

        state_init();
        state_inj_key_multi(three, 3u, 0x02u /* 左 Shift */, 2u /* 点按 */, 5u);
        pump();
        CHECK(has_key(&g_out, 0x04));
        CHECK_EQ(g_out.kbd_mod, 0x02u);
        CHECK_EQ(g_inj.multi_active, 1u);

        for (i = 0; i < 8; i++) { state_tick_1ms(); }   /* 5ms 之后应当自动松开 */
        pump();
        CHECK(!has_key(&g_out, 0x04));
        CHECK(!has_key(&g_out, 0x05));
        CHECK(!has_key(&g_out, 0x06));
        CHECK_EQ(g_out.kbd_mod, 0u);
        CHECK_EQ(g_inj.multi_active, 0u);
        CHECK_EQ(state_inj_guard_trips(), 0u);          /* ★ 不该走到卡键保护那一步 */

        /* 停火要能取消还没到期的点按（键由 panic 清掉，定时器也要清） */
        state_init();
        state_inj_key_multi(three, 3u, 0u, 2u, 5000u);
        state_tick_1ms();
        state_inj_panic();
        CHECK_EQ(g_inj.multi_active, 0u);
        for (i = 0; i < 20; i++) { state_tick_1ms(); }
        pump();
        CHECK(!has_key(&g_out, 0x04));
        CHECK_EQ(g_out.kbd_mod, 0u);
    }

    CASE("★ 多键组合与整帧原始鼠标");
    {
        uint8_t three[3] = { 0x04u, 0x05u, 0x06u };

        state_init();
        state_inj_key_multi(three, 3u, 0x02u /* 左 Shift */, 0u /* 按下 */, 50u);
        pump();
        CHECK(has_key(&g_out, 0x04));
        CHECK(has_key(&g_out, 0x05));
        CHECK(has_key(&g_out, 0x06));
        CHECK_EQ(g_out.kbd_mod, 0x02u);

        state_inj_key_multi(three, 3u, 0x02u, 1u /* 释放 */, 50u);
        pump();
        CHECK(!has_key(&g_out, 0x04));
        CHECK_EQ(g_out.kbd_mod, 0u);

        /* 整帧：按键绝对态 + 位移直达（不受细分影响） */
        state_init();
        state_inj_raw_frame(0x05u /* 左+中 */, 11, -4, 0, 0, 0);
        pump();
        CHECK_EQ(g_out.btn_mask, 0x05u);
        CHECK_EQ(g_out.dx, 11);
        CHECK_EQ(g_out.dy, -4);
        CHECK_EQ(state_inj_unrepresentable(), 0u);

        /* pan/tilt 现在表达不出来 → 必须计数（不静默丢） */
        state_inj_raw_frame(0u, 0, 0, 0, 3, -2);
        CHECK_EQ(state_inj_unrepresentable(), 1u);
    }

    CASE("非法按键号（0 / 6..31）一律忽略，绝不误伤别的键");
    {
        state_init();
        state_mask_set_button(0, 1);
        state_mask_set_button(6, 1);
        state_mask_set_button(0x1F, 1);
        CHECK_EQ(g_mask.btn_mask, 0);
    }

    CASE("解除屏蔽(3)：位图与透传同时恢复");
    {
        state_init();
        state_mask_set_button(3, 1);
        state_mask_set_button(3, 0);
        CHECK_EQ(g_mask.btn_mask, 0);
        state_real_set_buttons(BTN_M);
        pump();
        CHECK_EQ(g_out.btn_mask, BTN_M);
    }

    /* ---- ★ 端点忙时的位移补偿（2026-10-15 修的"bInterval 一错就丢 15/16"） ---- */
    CASE("已取走的位移可以整段放回：不丢、不重复");
    {
        state_init();
        state_real_add_move(30, -7, 0);
        state_inj_add_move(12, 5);
        pump();                                   /* 这一拍"发不出去" */
        CHECK_EQ(g_out.dx, 42);
        CHECK_EQ(g_out.dy, -2);

        state_inj_return_move(g_out.dx, g_out.dy, g_out.wheel);
        pump();                                   /* 下一拍必须原样再来一次 */
        CHECK_EQ(g_out.dx, 42);
        CHECK_EQ(g_out.dy, -2);

        pump();                                   /* 而且不能重复累加 */
        CHECK_EQ(g_out.dx, 0);
        CHECK_EQ(g_out.dy, 0);
    }

    CASE("放回也饱和：不会把队列撑成负值/回绕");
    {
        state_init();
        state_inj_return_move(40000, -40000, 200);
        CHECK_EQ(g_inj.queue_dx, 0x7FFF);
        CHECK_EQ(g_inj.queue_dy, -0x7FFF);
        CHECK_EQ(g_inj.acc_wheel, 127);
    }
}

static void test_r3_report_keeps_real(void)
{
    printf("\n== state.c · R3 上位机永远看得到真实值 ==\n");

    CASE("R3：按键被屏蔽时，real 上报仍是原始值");
    {
        state_init();
        state_real_set_buttons(BTN_L | BTN_R);
        state_mask_set_button(1, 1);                     /* 屏蔽左键 */
        pump();
        CHECK_EQ(g_out.btn_mask, BTN_R);                 /* 透传出去只剩右键 */

        /* ★ 上位机读到的 real 必须是 BTN_L|BTN_R（人手实际按了什么） */
        CHECK_EQ(state_real_button_report(), BTN_L | BTN_R);
        CHECK_EQ(state_inj_button_report(), 0);
    }
}

static void test_r2_axis_mask(void)
{
    printf("\n== state.c · R2 轴屏蔽与积压清除 ==\n");

    CASE("R2a：X 轴屏蔽 → 真实 X 被丢弃，Y 照常");
    {
        state_init();
        state_real_add_move(100, 50, 0);
        state_mask_set_axis(0, 1);                       /* 屏蔽 X */
        pump();
        CHECK_EQ(g_out.dx, 0);
        CHECK_EQ(g_out.dy, 50);
    }

    CASE("R2b：★ 解除屏蔽后【不补发】屏蔽期间累积的历史位移");
    {
        state_init();
        state_mask_set_axis(0, 1);                       /* 先屏蔽 X */

        state_real_add_move(200, 0, 0);                  /* 屏蔽期间人手移动 200px */
        pump();
        CHECK_EQ(g_out.dx, 0);                           /* 这段不能出去 */

        state_mask_set_axis(0, 0);                       /* 解除屏蔽 */
        pump();
        CHECK_EQ(g_out.dx, 0);                           /* ★★ 绝不能补发 200px！ */
    }

    CASE("R2c：屏蔽【开启】的瞬间也清积压");
    {
        state_init();
        state_real_add_move(80, 0, 0);                   /* 先累积 80px */
        state_mask_set_axis(0, 1);                       /* 再开启屏蔽 */
        pump();
        CHECK_EQ(g_out.dx, 0);                           /* 累积的 80 被清掉 */

        state_mask_set_axis(0, 0);
        pump();
        CHECK_EQ(g_out.dx, 0);                           /* 解除后依然不补发 */
    }

    CASE("R2d：轴屏蔽不影响注入位移");
    {
        state_init();
        state_mask_set_axis(0, 1);
        state_mask_set_axis(1, 1);
        state_inj_add_move(30, -20);
        pump();
        CHECK_EQ(g_out.dx, 30);                          /* ★ 注入照发 */
        CHECK_EQ(g_out.dy, -20);
    }

    CASE("R2e：clear_all 也清积压");
    {
        state_init();
        state_mask_set_axis(0, 1);
        state_real_add_move(60, 60, 0);
        state_mask_clear_all();
        pump();
        CHECK_EQ(g_out.dx, 0);
        CHECK_EQ(g_out.dy, 0);
    }
}

static void test_merge(void)
{
    uint8_t keys[6] = {0};

    printf("\n== state.c · 真实+注入 合并 ==\n");

    CASE("位移相加");
    {
        state_init();
        state_real_add_move(10, -5, 1);
        state_inj_add_move(3, 7);
        pump();
        CHECK_EQ(g_out.dx, 13);
        CHECK_EQ(g_out.dy, 2);
        CHECK_EQ(g_out.wheel, 1);
    }

    CASE("按键按位或");
    {
        state_init();
        state_real_set_buttons(BTN_R);
        state_inj_set_buttons(BTN_L);
        pump();
        CHECK_EQ(g_out.btn_mask, BTN_L | BTN_R);
    }

    CASE("键盘键与修饰键都合并");
    {
        state_init();
        keys[0] = 0x04;
        state_real_set_keyboard(0x02, keys);             /* 真实 Shift+A */
        state_inj_tap(0x00, 0x05, 500);                  /* 注入 B */
        pump();
        CHECK_EQ(g_out.kbd_mod, 0x02);
        CHECK(has_key(&g_out, 0x04));
        CHECK(has_key(&g_out, 0x05));
    }

    CASE("位移饱和不溢出");
    {
        state_init();
        state_real_add_move(30000, 30000, 0);
        state_inj_add_move(30000, 30000);
        pump();
        CHECK_EQ(g_out.dx, 32767);                       /* 钳位，不是回绕 */
        CHECK_EQ(g_out.dy, 32767);
    }
}

static void test_pass_modes(void)
{
    uint8_t keys[6] = {0};

    printf("\n== state.c · 透传模式矩阵 ==\n");

    CASE("PASS_BOTH：真实键鼠都过");
    {
        state_init();
        state_real_add_move(5, 5, 0);
        state_real_set_buttons(BTN_L);
        keys[0] = 0x04;
        state_real_set_keyboard(0, keys);
        pump();
        CHECK_EQ(g_out.dx, 5);
        CHECK_EQ(g_out.btn_mask, BTN_L);
        CHECK(has_key(&g_out, 0x04));
    }

    CASE("PASS_KBD_ONLY：真实鼠标被挡，键盘过，注入都过");
    {
        state_init();
        state_set_pass_mode(PASS_KBD_ONLY);
        state_real_add_move(5, 5, 0);
        state_real_set_buttons(BTN_L);
        keys[0] = 0x04;
        state_real_set_keyboard(0, keys);
        state_inj_add_move(9, 9);
        state_inj_set_buttons(BTN_R);
        pump();
        CHECK_EQ(g_out.dx, 9);                           /* 只剩注入 */
        CHECK_EQ(g_out.btn_mask, BTN_R);                 /* 真实左键被挡 */
        CHECK(has_key(&g_out, 0x04));                    /* 真实键盘仍过 */
    }

    CASE("PASS_MOUSE_ONLY：真实键盘被挡，鼠标过");
    {
        state_init();
        state_set_pass_mode(PASS_MOUSE_ONLY);
        state_real_add_move(5, 5, 0);
        keys[0] = 0x04;
        state_real_set_keyboard(0, keys);
        pump();
        CHECK_EQ(g_out.dx, 5);
        CHECK_EQ(has_key(&g_out, 0x04), 0);
    }

    CASE("PASS_OFF：真实全挡，注入全过");
    {
        state_init();
        state_set_pass_mode(PASS_OFF);
        state_real_add_move(5, 5, 0);
        state_real_set_buttons(BTN_L);
        keys[0] = 0x04;
        state_real_set_keyboard(0, keys);
        state_inj_add_move(7, 7);
        state_inj_set_buttons(BTN_R);
        pump();
        CHECK_EQ(g_out.dx, 7);
        CHECK_EQ(g_out.btn_mask, BTN_R);
        CHECK_EQ(has_key(&g_out, 0x04), 0);
    }

    CASE("切模式时释放被关那条路的持续态（防卡键）");
    {
        state_init();
        state_real_set_buttons(BTN_L);
        keys[0] = 0x04;
        state_real_set_keyboard(0, keys);
        state_set_pass_mode(PASS_MOUSE_ONLY);            /* 关掉键盘透传 */
        pump();
        CHECK_EQ(has_key(&g_out, 0x04), 0);
        CHECK_EQ(state_real_kbd_mod(), 0);               /* 真实态已被清，不会卡住 */
    }
}

static void test_timers_and_safety(void)
{
    uint8_t keys[6] = {0};

    printf("\n== state.c · 定时器与安全 ==\n");

    CASE("KEY_TAP 到期自动弹起");
    {
        state_init();
        state_inj_tap(0, 0x04, 30);
        pump();
        CHECK(has_key(&g_out, 0x04));
        advance_ms(20);
        pump();
        CHECK(has_key(&g_out, 0x04));                    /* 未到期仍按住 */
        advance_ms(15);
        pump();
        CHECK_EQ(has_key(&g_out, 0x04), 0);              /* ★ 已弹起 */
    }

    CASE("CLICK 到期自动弹起");
    {
        state_init();
        state_inj_click(BTN_L, 25);
        pump();
        CHECK_EQ(g_out.btn_mask, BTN_L);
        advance_ms(30);
        pump();
        CHECK_EQ(g_out.btn_mask, 0);                     /* ★ 已弹起，不卡键 */
    }

    CASE("★ 卡键保护：注入键盘超过阈值强制释放");
    {
        state_init();
        g_cfg.kbd_hold_guard_ms = 100;
        keys[0] = 0x04;
        state_inj_set_keyboard(0x00, keys);              /* 一直按着不松 */
        advance_ms(50);
        pump();
        CHECK(has_key(&g_out, 0x04));                    /* 还没超时 */
        advance_ms(80);
        pump();
        CHECK_EQ(has_key(&g_out, 0x04), 0);              /* ★ 被强制释放 */
    }

    CASE("★ 卡键保护只在上位机静默期间计满（正常长按不许被打断）");
    {
        state_init();
        g_cfg.kbd_hold_guard_ms = 100;
        keys[0] = 0x04;                                  /* W：走路要一直按着 */
        state_inj_set_keyboard(0x00, keys);

        /* 上位机每 50ms 发一条命令 ⇒ 计时不断被重置，永远不该被强制释放 */
        {
            int i;
            for (i = 0; i < 20; i++)          /* 累计 1000ms，远超 100ms 阈值 */
            {
                advance_ms(50);
                state_inj_note_cmd();
                pump();
                if (!has_key(&g_out, 0x04)) { break; }
            }
        }
        CHECK(has_key(&g_out, 0x04));                    /* ★ 一直是按着的 */

        /* 上位机停了 ⇒ 这才该计满 */
        advance_ms(150);
        pump();
        CHECK_EQ(has_key(&g_out, 0x04), 0);              /* ★ 现在才释放 */
    }

    CASE("★ 透传兜底：主机栈报活后才武装，失活超过窗口释放真实持续态");
    {
        state_init();
        state_real_set_buttons(BTN_L);
        keys[0] = 0x04;
        state_real_set_keyboard(0, keys);

        /* 没报过活之前不许动真实输入（宁可不动，也不能凭空松掉用户按着的键） */
        advance_ms(5000);
        CHECK_EQ(g_real.btn_mask, BTN_L);
        CHECK_EQ(state_real_guard_trips(), 0);

        state_real_note_alive();
        advance_ms(500);
        pump();
        CHECK_EQ(g_real.btn_mask, BTN_L);                /* 还在窗口内，不动 */

        advance_ms(REAL_HOST_SILENCE_GUARD_MS + 10u);
        CHECK_EQ(g_real.btn_mask, 0);                    /* ★ 释放，避免"一直按住" */
        CHECK_EQ(g_real.kbd_mod, 0);
        pump();                                          /* 取一拍看输出 */
        CHECK_EQ(has_key(&g_out, 0x04), 0);
        CHECK_EQ(g_out.btn_mask, 0);
        CHECK_EQ(state_real_guard_trips(), 1);
    }

    CASE("★ 屏蔽时效到期准时解除（不依赖上位机再发命令）");
    {
        state_init();
        keys[0] = 0x04;
        state_real_set_keyboard(0, keys);
        state_mask_set_keyboard_all(60);
        pump();
        CHECK_EQ(has_key(&g_out, 0x04), 0);
        advance_ms(70);                                  /* 什么都不做，只等 */
        pump();
        CHECK(has_key(&g_out, 0x04));                    /* ★ 自动恢复 */
    }

    CASE("PANIC：清注入 + 释放注入键/按键，但【不动真实输入】");
    {
        state_init();
        state_real_add_move(11, 22, 0);
        state_real_set_buttons(BTN_R);
        keys[0] = 0x04;
        state_real_set_keyboard(0, keys);

        state_inj_add_move(99, 99);
        state_inj_set_buttons(BTN_L);
        state_inj_tap(0, 0x05, 500);

        state_inj_panic();
        pump();

        CHECK_EQ(g_out.dx, 11);                          /* ★ 真实位移还在 */
        CHECK_EQ(g_out.dy, 22);
        CHECK_EQ(g_out.btn_mask, BTN_R);                 /* ★ 真实按键还在 */
        CHECK(has_key(&g_out, 0x04));                    /* ★ 真实键盘还在 */
        CHECK_EQ(g_out.btn_mask & BTN_L, 0);             /* 注入左键已释放 */
        CHECK_EQ(has_key(&g_out, 0x05), 0);              /* 注入键已释放 */
    }

    CASE("CANCEL_MOVE：只清待发位移，不动按键");
    {
        state_init();
        state_inj_add_move(50, 50);
        state_inj_set_buttons(BTN_L);
        state_inj_cancel_move();
        pump();
        CHECK_EQ(g_out.dx, 0);
        CHECK_EQ(g_out.btn_mask, BTN_L);                 /* 按键不受影响 */
    }

    CASE("真实设备掉线 → 清持续态，但不抹掉已发生的位移");
    {
        state_init();
        state_real_add_move(17, 0, 0);
        state_real_set_buttons(BTN_L);
        state_real_set_present(0x02, 1);
        state_real_set_present(0x02, 0);                 /* 鼠标拔了 */
        pump();
        CHECK_EQ(g_out.btn_mask, 0);                     /* 幽灵按键被清 */
        CHECK_EQ(g_out.dx, 17);                          /* 位移保留 */
    }
}

static void test_smoothing(void)
{
    printf("\n== state.c · 轨迹细分 ==\n");

    CASE("细分关闭 → 一帧位移一帧发完（directSend 语义）");
    {
        state_init();
        state_set_smooth(0, 1, 0);
        state_inj_add_move(100, 0);
        pump();
        CHECK_EQ(g_out.dx, 100);
    }

    CASE("细分开启 → 分多帧发完，总和不丢");
    {
        state_init();
        state_set_smooth(1, 4, 8);
        state_inj_add_move(40, 0);
        {
            int32_t total = 0;
            int i;
            for (i = 0; i < 20; i++) { pump(); total += g_out.dx; }
            CHECK_EQ(total, 40);                         /* ★ 总量必须守恒 */
        }
    }

    CASE("细分开启但小于 maxstep → 一次发完");
    {
        state_init();
        state_set_smooth(1, 4, 8);
        state_inj_add_move(5, 0);
        pump();
        CHECK_EQ(g_out.dx, 5);
    }

    /* ---- ★ CMD_MOVE_RAW 的"强制直达"（docs/01 §1.4 的契约） ----
     * 曾经 CMD_MOVE_RAW 与 CMD_MOVE 走同一段代码：开启细分后两者完全一样，
     * 于是"一帧位移必须一帧发完"的 directSend 语义被无声破坏。 */
    CASE("★ MOVE_RAW：开启细分也必须一帧发完，且与普通 MOVE 行为不同");
    {
        /* 普通 MOVE：被摊开 */
        state_init();
        state_set_smooth(1, 4, 8);      /* 细分开启 */
        state_inj_add_move(40, 0);
        pump();
        CHECK_EQ(g_out.dx, 10);         /* 40/4，摊开 */

        /* 直达 MOVE_RAW：同样的数值、同样的细分设置，必须一帧发完 */
        state_init();
        state_set_smooth(1, 4, 8);
        state_inj_add_move_raw(40, 0);
        pump();
        CHECK_EQ(g_out.dx, 40);         /* ★ 不许摊开 */
        pump();
        CHECK_EQ(g_out.dx, 0);          /* 也没有残留 */
    }

    CASE("★ MOVE_RAW 与普通 MOVE 同一拍到达：两者都要发全（总量守恒）");
    {
        state_init();
        state_set_smooth(1, 4, 8);
        state_inj_add_move(40, 0);
        state_inj_add_move_raw(7, 0);
        {
            int32_t total = 0;
            int i;
            for (i = 0; i < 20; i++) { pump(); total += g_out.dx; }
            CHECK_EQ(g_out.dx, 0);
            /* 第一拍 = raw 7 + 摊开的 10 = 17，之后继续摊开剩下的 30 */
            CHECK_EQ(total, 47);
        }
    }

    CASE("★ CANCEL_MOVE / PANIC 也要清掉直达位移（不能漏）");
    {
        state_init();
        state_inj_add_move_raw(50, 50);
        state_inj_cancel_move();
        pump();
        CHECK_EQ(g_out.dx, 0);
        CHECK_EQ(g_out.dy, 0);

        state_inj_add_move_raw(60, 60);
        state_inj_panic();
        pump();
        CHECK_EQ(g_out.dx, 0);
        CHECK_EQ(g_out.dy, 0);
    }

    CASE("★ MOVE_RAW 同样饱和（不许回绕）");
    {
        state_init();
        state_inj_add_move_raw(40000, -40000);
        CHECK_EQ(g_inj.raw_dx, 0x7FFF);
        CHECK_EQ(g_inj.raw_dy, -0x7FFF);
    }
}

/* ============================ main ============================ */

int main(void)
{
    printf("=== KM002 固件 · 纯逻辑单元测试 ===\n");

    test_proto();
    test_proto_drain();
    test_r1_mask_only_real();
    test_r3_report_keeps_real();
    test_r2_axis_mask();
    test_merge();
    test_pass_modes();
    test_timers_and_safety();
    test_smoothing();

    printf("\n----------------------------------------\n");
    printf("通过 %d 项，失败 %d 项  —— %s\n",
           g_pass, g_fail, (g_fail == 0) ? "\033[32m全部通过\033[0m" : "\033[31m有失败\033[0m");
    return (g_fail == 0) ? 0 : 1;
}
