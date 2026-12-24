/**
 * @file    safety.c
 * @brief   安全、看门狗、统计实现
 *
 * 看门狗策略：
 *   主循环每次迭代喂一次狗（safety_feed_watchdog）。超时约 1s。
 *   —— 主循环里不允许有 delay，所以"卡住"必然意味着真出故障，
 *      此时复位比带着错误状态继续跑更安全（尤其对注入类设备）。
 */

#include "safety.h"
#include "state.h"
#include "link.h"
#include "proto.h"
#include <string.h>

void link_log(const char *fmt, ...);

/* ============================ 统计 ============================ */

static volatile uint32_t s_hid_ticks;
static volatile uint32_t s_inj_sent;
static volatile uint32_t s_real_sent;
static volatile uint32_t s_kbd_sent;

void safety_stat_inc_hid_tick(void)          { s_hid_ticks++; }
void safety_stat_inc_inj_sent(uint32_t n)    { s_inj_sent  += n; }
void safety_stat_inc_real_sent(uint32_t n)   { s_real_sent += n; }
void safety_stat_inc_kbd_sent(uint32_t n)    { s_kbd_sent  += n; }
uint32_t safety_stat_hid_ticks(void)         { return s_hid_ticks; }
uint32_t safety_stat_inj_sent(void)          { return s_inj_sent; }
uint32_t safety_stat_real_sent(void)         { return s_real_sent; }
uint32_t safety_stat_kbd_sent(void)          { return s_kbd_sent; }

/* ============================ 故障 ============================ */

static volatile uint8_t s_fault = 0u;

void safety_set_fault(uint8_t code)
{
    s_fault = (code == 0u) ? 1u : code;
    link_log("FAULT code=%u", (unsigned)s_fault);
}

/**
 * @brief 置故障但**不打印**（供 NMI / HardFault 等异常上下文使用）
 *
 * ★★ 为什么必须分开：`link_log()` 里是 `vsnprintf` + 串口环形缓冲写入。
 *   在 HardFault 里做这件事有两个致命问题：
 *     1) 异常发生时栈可能已经损坏/接近耗尽，而 vsnprintf 要吃掉不少栈
 *        → **在异常处理里再触发一次异常**（典型结果是锁死，连看门狗复位都进不来）；
 *     2) 如果异常本来就发生在串口中断链路里，写环形缓冲会二次破坏状态。
 *   异常上下文只允许做"纯寄存器 + 少量内存"的动作，所以这里只置一个字节。
 */
void safety_set_fault_quiet(uint8_t code)
{
    s_fault = (code == 0u) ? 1u : code;
}

/**
 * @brief 清掉"操作性"故障（主机栈自愈成功后调用）
 *
 * ★ 只允许清 0xE6（"主机栈自愈已放弃"）—— 那条的成因会随自愈成功而消失。
 *   硬件/自检类故障（晶振、WCHNET 版本、网口初始化、Flash 回读/擦除）**必须保持锁存**：
 *   原因还在，清掉只会让红灯与上位机的故障码**说谎**，而这类问题恰恰需要人去看。
 */
void safety_clear_operational_fault(void)
{
    if (s_fault == 0xE6u)
    {
        s_fault = 0u;
        link_log("FAULT 0xE6 已清除（自愈成功）");
    }
}

uint8_t safety_in_fault(void)
{
    return s_fault;
}

void safety_clear_fault(void)
{
    s_fault = 0u;
}

/* ============================ 复位 ============================ */

void safety_reboot(void)
{
    /* 复位前先停火，避免复位瞬间键鼠卡在被控机侧 */
    state_inj_panic();

    IWDG_WriteAccessCmd(IWDG_WriteAccess_Enable);
    /* 不喂狗，直接触发软复位更干脆 */
    NVIC_SystemReset();
    for (;;) { }
}

/* ============================ 变化检测（推送式回读的触发点） ============================ */

static uint8_t s_prev_btn;
static uint8_t s_prev_mod;
static uint8_t s_prev_keys[6];
static uint8_t s_first = 1u;

uint8_t safety_reports_changed(void)
{
    uint8_t changed = 0u;

    if (g_cfg.sub_async == 0u)
    {
        return 0u;      /* 未订阅就不推送，避免无谓流量 */
    }

    {
        uint8_t btn = state_real_button_report();
        uint8_t mod = state_real_kbd_mod();
        const uint8_t *keys = state_real_kbd_keys();

        if (s_first)
        {
            s_first = 0u;
            changed = 1u;
            s_prev_btn = btn;
            s_prev_mod = mod;
            memcpy(s_prev_keys, keys, 6);
        }
        else if (btn != s_prev_btn)
        {
            /* ★ 按键变化走 ASYNC_BUTTON：这是 Apotheosis 热键判定最敏感的路径，
             *   必须在变化的那一次主循环迭代就推出去，不等任何周期。 */
            changed = 1u;
            s_prev_btn = btn;
            {
                uint8_t p[2];
                p[0] = state_real_button_report();
                p[1] = state_inj_button_report();
                link_broadcast(ASYNC_BUTTON, 0u, p, 2u);
            }
        }
        if (mod != s_prev_mod || memcmp(s_prev_keys, keys, 6u) != 0)
        {
            /* ★★ 布局必须与 dispatch_async_keys() 完全一致：u8 mod + u8 key[6] = 7 字节。
             * 2026-10-15 审计发现这里曾经只发 6 字节（且连 mod 都没带），
             * 而主机侧 janus_connection.cpp 的判据是 `payload.size() >= 7u`，
             * 于是**订阅之后永远没有一次键盘推送能进主机缓存** ——
             * physicalKeyPressed 会一直停在订阅瞬间的快照。
             * 两端都不能再各自"顺手"改这个布局：一条 7 字节，两边同源。 */
            uint8_t p[7];
            p[0] = mod;
            memcpy(&p[1], keys, 6u);
            changed = 1u;
            s_prev_mod = mod;
            memcpy(s_prev_keys, keys, 6);
            link_broadcast(ASYNC_KEY, 0u, p, 7u);
        }
    }
    return changed;
}

/* ============================ 看门狗 ============================ */

void safety_init(void)
{
    s_fault = 0u;
    s_hid_ticks = 0u;
    s_inj_sent = 0u;
    s_real_sent = 0u;
    s_kbd_sent = 0u;
    s_prev_btn = 0u;
    s_prev_mod = 0u;
    s_first = 1u;
    memset(s_prev_keys, 0, sizeof(s_prev_keys));

    /* 独立看门狗：LSI 约 40kHz（实测偏低），预分频 64 → 标称 625Hz。
     *
     * ★ 重装值 1250 ≈ 标称 2s（LSI 偏低时可达 4s）。
     *   原来写 625（标称 1s）在实机上出过问题（2026-10-16）：
     *   初始化后半段 + 主循环第一轮的 USB 主机枚举（官方栈全是 Delay_Ms 链）
     *   就能吃掉一个 1s 周期，于是芯片被自己的看门狗反复复位
     *   （实测周期 2.07s = 该板 LSI 下的看门狗周期）。
     *   现在两道保险：① main.c 每个初始化阶段和每轮主循环开头都喂狗；
     *   ② 周期留到 ~2s 标称。真"卡死"仍会在几秒内被复位，
     *   而注入/透传相关的安全语义（断连保护 500ms、卡键保护 2s/5s）
     *   都在主循环里，不依赖看门狗这一级。 */
    IWDG_WriteAccessCmd(IWDG_WriteAccess_Enable);
    IWDG_SetPrescaler(IWDG_Prescaler_64);
    IWDG_SetReload(1250u);
    IWDG_ReloadCounter();
    IWDG_Enable();

    link_log("iwdg on ~2s");
}

void safety_feed_watchdog(void)
{
    IWDG_ReloadCounter();
}
