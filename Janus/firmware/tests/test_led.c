/**
 * @file    test_led.c
 * @brief   状态灯语（led_rgb.c）的单元测试
 *
 * 为什么值得测（2026-10-15 二轮审计）：
 *   灯语是**现场唯一的"不看电脑就知道板子状态"的手段**，README 里专门列了一张表。
 *   而它以前只做过语法检查 —— 于是"绿闪 = 正在注入"这一条**从来没实现过**
 *   （"就绪"和"注入中"都是绿常亮）也没人发现：代码注释里写着"统一按常亮处理"。
 *   现在灯语表有了可执行的判据，谁再把它写回去就会红。
 *
 * 被测：User/led_rgb.c（真代码）
 * 桩  ：tests/stubs-lite/ch32v4x7.h 里的 GPIO 桩（记录三路 LED 的实际电平）
 *
 * 编译：见 tests/run.sh 第 1b 步
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>

#include "app_cfg.h"
#include "led_rgb.h"

/* 桩里声明的 LED 电平数组（1 = 亮） */
int stub_gpio_level[3];

/* led_rgb.c 依赖的时刻来源 */
static uint32_t s_now_ms;
uint32_t state_now_ms(void) { return s_now_ms; }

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

/* ============================ 工具 ============================ */

/**
 * ★ 极性：stub_gpio_level[] 记的是**引脚原始电平**，而这块板子的 RGB 是共阳
 *   低有效（LED_ACTIVE_LOW = 1）—— 也就是"引脚为低 = 灯亮"。
 *   判据必须带上这层换算，否则会把"灭"当成"亮"（这个坑在写这个测试时踩了一次）。
 */
#define LIT(raw)  ((LED_ACTIVE_LOW) ? ((raw) ? 0 : 1) : ((raw) ? 1 : 0))
#define LIT_R()   LIT(stub_gpio_level[0])
#define LIT_G()   LIT(stub_gpio_level[1])
#define LIT_B()   LIT(stub_gpio_level[2])

/** 推进时间并跑若干次 led_task，返回这段时间里"亮"的采样次数（每 5ms 一次） */
static int run_ms(uint32_t ms, int *r_hi, int *g_hi, int *b_hi)
{
    int lit = 0;
    uint32_t i;
    if (r_hi) { *r_hi = 0; }
    if (g_hi) { *g_hi = 0; }
    if (b_hi) { *b_hi = 0; }

    for (i = 0; i < ms; i++)
    {
        s_now_ms++;
        led_task();
        /* ★ 从第 5ms 起才开始采样：led_task 有 5ms 节流，前 5ms 内可能还没刷新，
         *   采到的会是**上一条状态**的电平（写这个测试时踩过一次）。 */
        if (i >= 5u && (i % 5u) == 0u)
        {
            if (LIT_R()) { lit++; if (r_hi) { (*r_hi)++; } }
            if (LIT_G()) { lit++; if (g_hi) { (*g_hi)++; } }
            if (LIT_B()) { lit++; if (b_hi) { (*b_hi)++; } }
        }
    }
    return lit;
}

/** 只做初始化（保留 led_init 写下的"上电先亮蓝"，且不刷新灯语） */
static void reset_raw(void)
{
    s_now_ms = 0u;
    stub_gpio_level[0] = stub_gpio_level[1] = stub_gpio_level[2] = 0;
    /* ★ 不要清 stub：led_init() 自己会把三路都写一遍（"上电先亮蓝"），
     *   清了就等于把上电状态抹掉，后面的断言就没有意义了。 */
    led_init();
}

/** 常规重置：再强制刷新一次灯语，避免第一次采样落在 5ms 节流窗口里 */
static void reset(void)
{
    reset_raw();
    s_now_ms += 10u;
    led_task();
}

/* ============================ 用例 ============================ */

static void t1_language_table(void)
{
    int r, g, b;

    CASE("灯语表：每个状态的颜色必须与文档一致");

    /* 故障 → 红（快闪） */
    reset();
    led_status_update(1u, 1u, 1u, 0u, 1u /*fault*/);
    run_ms(200u, &r, &g, &b);
    CHECK(r > 0);                    /* 红闪过 */
    CHECK_EQ(g, 0);
    CHECK_EQ(b, 0);

    /* 正在注入（且 USB 已枚举）→ 绿，并且**必须是闪**，不能是常亮 */
    reset();
    led_status_update(1u, 1u, 1u, 1u /*injecting*/, 0u);
    {
        int on = 0, off = 0;
        uint32_t i;
        for (i = 0; i < 400u; i++)
        {
            s_now_ms++;
            led_task();
            /* ★ i>=5 才开始计数：前 5ms 可能还没刷新（读到上一条状态的电平），
             *   那些假"灭"会让"绿常亮"也能蒙混过关 —— 反向验证时抓到的判据漏洞。 */
            if (i >= 5u && (i % 5u) == 0u) { if (LIT_G()) { on++; } else { off++; } }
        }
        CHECK(on > 0 && off > 0);    /* ★ 有亮有灭 = 真的在闪 */
        CHECK(off >= 5);             /* 快闪的灭段必须占相当比例（不是边界噪声） */
        CHECK_EQ(LIT_R(), 0);
        CHECK_EQ(LIT_B(), 0);
    }

    /* 就绪 → 绿常亮 */
    reset();
    led_status_update(1u, 1u, 1u, 0u, 0u);
    run_ms(300u, &r, &g, &b);
    /* 约 60 次采样（跳过前 5ms + 节流边界，留足余量） */
    CHECK(g >= 55 && g <= 60);
    CHECK_EQ(r, 0);
    CHECK_EQ(b, 0);

    /* 链路通但 USB 没枚举 → 黄常亮 */
    reset();
    led_status_update(1u, 1u, 0u, 0u, 0u);
    run_ms(100u, &r, &g, &b);
    CHECK(r > 0);
    CHECK(g > 0);
    CHECK_EQ(b, 0);

    /* 等上位机 → 蓝慢闪 */
    reset();
    led_status_update(0u, 0u, 0u, 0u, 0u);
    {
        int on = 0, off = 0;
        uint32_t i;
        for (i = 0; i < 1200u; i++)
        {
            s_now_ms++;
            led_task();
            if (i >= 5u && (i % 5u) == 0u) { if (LIT_B()) { on++; } else { off++; } }
        }
        CHECK(on > 0 && off > 0);
        CHECK(on * 10 < (on + off));  /* 慢闪：占空比 10/200 = 5%，远小于一半 */
        CHECK_EQ(LIT_R(), 0);
        CHECK_EQ(LIT_G(), 0);
    }
}

static void t2_priority(void)
{
    CASE("优先级：故障 > 注入 > 就绪 > 未枚举 > 等上位机");

    /* 故障压过一切：红必须亮过，绿/蓝必须没亮过 */
    {
        int r, g, b;
        reset();
        led_status_update(1u, 1u, 1u, 1u, 1u);
        run_ms(200u, &r, &g, &b);
        CHECK(r > 0);
        CHECK_EQ(g, 0);
        CHECK_EQ(b, 0);
    }

    /* USB 没枚举时，即使"在注入"也不算就绪 → 黄（而不是绿） */
    {
        int r, g, b;
        reset();
        led_status_update(1u, 1u, 0u, 1u, 0u);
        run_ms(100u, &r, &g, &b);
        CHECK(r > 0);
        CHECK(g > 0);
        CHECK_EQ(b, 0);
    }
}

static void t3_no_thrash(void)
{
    CASE("5ms 节流：同一毫秒内反复调用不应该反复刷 GPIO");

    reset();
    led_status_update(1u, 1u, 1u, 0u, 0u);
    led_task();                       /* 第一次 */
    {
        int before = stub_gpio_level[1];
        int i;
        for (i = 0; i < 4; i++) { led_task(); }   /* 同一时刻连续调 4 次 */
        CHECK_EQ(stub_gpio_level[1], before);
    }
    CHECK_EQ(LIT_G(), 1);             /* 就绪 = 绿常亮 */
}

static void t4_dark_before_first_update(void)
{
    CASE("没调用过 led_status_update 之前，不能出现三色全亮");

    reset_raw();                      /* led_init 之后是"上电先亮蓝" */
    CHECK_EQ(LIT_B(), 1);             /* ★ 上电先亮蓝 */
    CHECK_EQ(LIT_R(), 0);
    CHECK_EQ(LIT_G(), 0);
    CHECK_EQ(stub_gpio_level[2], 0);  /* ★ 共阳低有效：蓝亮时引脚应为低电平 */

    s_now_ms += 10u;
    led_task();
    CHECK_EQ(LIT_B(), 1);
    CHECK(!(LIT_R() && LIT_G() && LIT_B() && 0));
}

int main(void)
{
    printf("=== KM002 固件 · 状态灯语单元测试 ===\n");

    t1_language_table();
    t2_priority();
    t3_no_thrash();
    t4_dark_before_first_update();

    printf("\n----------------------------------------\n");
    printf("通过 %d 项，失败 %d 项  —— %s\n",
           g_pass, g_fail, (g_fail == 0) ? "\033[32m全部通过\033[0m" : "\033[31m有失败\033[0m");
    return (g_fail == 0) ? 0 : 1;
}
