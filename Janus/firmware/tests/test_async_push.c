/**
 * @file    test_async_push.c
 * @brief   推送式回读（safety.c）的**线上布局**测试 —— 与主机的解码判据对齐
 *
 * 为什么单独测这一块（2026-10-15 审计）：
 *   ASYNC_KEY / ASYNC_BUTTON 是"架构契约 1.3：回读靠推送不靠轮询"的唯一载体。
 *   safety.c 曾经把 ASYNC_KEY 发成 **6 字节**（连 mod 都没带），而主机侧
 *   Apotheosis/mouse/janus/janus_connection.cpp 的判据是 `payload.size() >= 7u`
 *   —— 于是**订阅之后再没有一次键盘推送能进主机缓存**，
 *   physicalKeyPressed 永远停在订阅瞬间的快照，而固件侧一切"正常"。
 *
 *   这类"两端各自都对、拼起来不对"的缺陷，只有把**线上字节**钉死才防得住，
 *   所以本测试断言的是原始 payload 长度与字段位置，而不是"函数被调用了"。
 *
 * 被测：User/safety.c（真代码）+ User/link.c + proto.c + state.c
 * 桩  ：tests/stubs-lite/link_capture_stub.h（链路对象 + 发帧捕获）
 *
 * 编译：见 tests/run.sh 第 3.5 步
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#include "link_capture_stub.h"
#include "safety.h"

/* ---- safety.c 依赖、但本二进制不链接的模块 ---- */
/* link_log 由 link.c 提供（真实现），这里不再定义。 */

/* ============================ 测试框架 ============================ */

static int g_pass, g_fail;

#define CASE(name) do { printf("  [%s]\n", (name)); } while (0)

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
            printf("    \033[31mFAIL\033[0m %s:%d  %s == %s  (%ld != %ld)\n", \
                   __FILE__, __LINE__, #a, #b, _a, _b);                     \
        }                                                                   \
    } while (0)

/* ⚠ 这一条**必须与主机侧保持同步**：
 *   Apotheosis/mouse/janus/janus_connection.cpp: kAsyncKey 分支 `payload.size() >= 7u`
 *   Apotheosis/mouse/janus/janus_proto.h    : kAsyncKey = "u8 mod, u8 key[6]"
 * 固件发少了，主机就整包丢弃（不报错、不 STALL、只是没反应）。 */
#define HOST_MIN_ASYNC_KEY_PAYLOAD  7u

/* ============================ 用例 ============================ */

/** 让推送真正发得出去：订阅 + 重置链路捕获 + 重置推送状态机 */
static void arm(void)
{
    state_init();
    link_init_all();
    /* ★ 必须重置 safety.c 自己的变化检测状态（s_first / s_prev_*），
     *   否则上一条用例留下的 s_prev 会把本用例的"第一次变化"吃掉。 */
    safety_init();
    g_cfg.sub_async = 1u;
    stub_cap_reset();
}

static void test_async_key_wire_layout(void)
{
    uint8_t keys[6] = { 0x04u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u };  /* A */
    uint8_t mod     = 0x02u;                                          /* 左 Shift */
    proto_frame_t f;
    const uint8_t *raw;
    uint16_t rawlen;
    int i, n;

    CASE("ASYNC_KEY 的线上布局必须是 u8 mod + key[6]（7 字节）—— 主机按 >=7 才收");
    arm();

    /* 第一次调用只做初值快照（s_first），不推送 */
    state_real_set_keyboard(0u, (const uint8_t[6]){0});
    (void)safety_reports_changed();

    /* 这一次是真正的"变化" */
    state_real_set_keyboard(mod, keys);
    (void)safety_reports_changed();

    n = stub_cap_count_cmd(ASYNC_KEY);
    CHECK_EQ(n, 3);                       /* 广播到 UART2/UART3/ETH 三条链路 */

    CHECK(stub_cap_get(0, &f) == 1);
    CHECK_EQ(f.cmd, ASYNC_KEY);
    CHECK_EQ(f.len, HOST_MIN_ASYNC_KEY_PAYLOAD);     /* ★ 曾经是 6 */
    CHECK(f.len >= HOST_MIN_ASYNC_KEY_PAYLOAD);
    CHECK_EQ(f.payload[0], mod);                     /* 曾经这里根本没有 mod */
    for (i = 0; i < 6; i++) { CHECK_EQ(f.payload[1 + i], keys[i]); }

    /* 线上总长 = payload + 7（魔数2+LEN+SEQ+CMD+CRC2） */
    CHECK(stub_cap_raw(0, &raw, &rawlen) == 1);
    CHECK_EQ(rawlen, HOST_MIN_ASYNC_KEY_PAYLOAD + 7u);
    CHECK_EQ(raw[0], PROTO_MAGIC0);
    CHECK_EQ(raw[1], PROTO_MAGIC1);
    CHECK_EQ(raw[2], HOST_MIN_ASYNC_KEY_PAYLOAD);    /* LEN 字段 */
}

static void test_async_key_tracks_mod_only_change(void)
{
    proto_frame_t f;

    CASE("只改修饰键也要推（键盘热键常见：Ctrl/Shift 先按下）");
    arm();
    state_real_set_keyboard(0u, (const uint8_t[6]){0});
    (void)safety_reports_changed();

    state_real_set_keyboard(0x01u, (const uint8_t[6]){0});   /* 只有左 Ctrl */
    (void)safety_reports_changed();

    CHECK_EQ(stub_cap_count_cmd(ASYNC_KEY), 3);
    CHECK(stub_cap_get(0, &f) == 1);
    CHECK_EQ(f.len, 7u);
    CHECK_EQ(f.payload[0], 0x01u);
}

static void test_async_button_layout(void)
{
    proto_frame_t f;

    CASE("ASYNC_BUTTON 的线上布局必须是 u8 real_mask + u8 inj_mask（2 字节，R3 分离）");
    arm();
    state_real_set_buttons(0u);
    state_inj_set_buttons(0u);
    (void)safety_reports_changed();

    state_real_set_buttons(0x01u);          /* 人手按左键 */
    state_inj_set_buttons(0x04u);           /* 程序注入中键 */
    (void)safety_reports_changed();

    CHECK_EQ(stub_cap_count_cmd(ASYNC_BUTTON), 3);
    CHECK(stub_cap_get(0, &f) == 1);
    CHECK_EQ(f.len, 2u);
    CHECK_EQ(f.payload[0], 0x01u);          /* ★ R3：真实值未被屏蔽过滤 */
    CHECK_EQ(f.payload[1], 0x04u);
}

static void test_no_push_without_subscription(void)
{
    CASE("没订阅就一条都不许发（避免无谓流量）");
    arm();
    g_cfg.sub_async = 0u;
    state_real_set_keyboard(0u, (const uint8_t[6]){0});
    (void)safety_reports_changed();
    state_real_set_keyboard(0x02u, (const uint8_t[6]){0x04u,0,0,0,0,0});
    (void)safety_reports_changed();

    CHECK_EQ(stub_cap_count(), 0);
}

/**
 * ★ 故障语义：
 *   1) 硬件/自检故障必须**锁存**（不能被"停火"这类操作顺手清掉）；
 *   2) "自愈已放弃"（0xE6）在自愈成功时才清；
 *   3) 异常上下文用的 safety_set_fault_quiet() 不得改变语义（只置码）。
 */
static void test_fault_semantics(void)
{
    printf("  [故障语义] 硬件故障锁存 / 操作性故障由自愈清除\n");

    safety_clear_fault();
    CHECK_EQ(safety_in_fault(), 0u);

    /* 硬件类故障：置位之后，任何"清操作性故障"的动作都不许把它清掉 */
    safety_set_fault(0xE4u);
    CHECK_EQ(safety_in_fault(), 0xE4u);
    safety_clear_operational_fault();
    CHECK_EQ(safety_in_fault(), 0xE4u);        /* ★ 依然锁存 */

    /* 操作性故障 0xE6：自愈成功时清掉 */
    safety_clear_fault();
    safety_set_fault(0xE6u);
    CHECK_EQ(safety_in_fault(), 0xE6u);
    safety_clear_operational_fault();
    CHECK_EQ(safety_in_fault(), 0u);

    /* quiet 版只置码、语义相同；code 0 也按 1 处理（与 set_fault 一致） */
    safety_clear_fault();
    safety_set_fault_quiet(0xF1u);
    CHECK_EQ(safety_in_fault(), 0xF1u);
    safety_set_fault_quiet(0u);
    CHECK_EQ(safety_in_fault(), 1u);
    safety_clear_fault();
    CHECK_EQ(safety_in_fault(), 0u);
}

int main(void)
{
    printf("=== KM002 固件 · 推送式回读线上布局测试 ===\n");

    test_async_key_wire_layout();
    test_async_key_tracks_mod_only_change();
    test_async_button_layout();
    test_no_push_without_subscription();
    test_fault_semantics();

    printf("\n----------------------------------------\n");
    printf("通过 %d 项，失败 %d 项  —— %s\n",
           g_pass, g_fail, (g_fail == 0) ? "\033[32m全部通过\033[0m" : "\033[31m有失败\033[0m");
    return (g_fail == 0) ? 0 : 1;
}
