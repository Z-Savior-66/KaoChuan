/**
 * @file    crit.h
 * @brief   极短的临界区（保存/恢复全局中断使能）
 *
 * ============================================================================
 * 为什么需要它（2026-10-15 审计）
 * ============================================================================
 * state.c 里的 g_real / g_inj / g_mask / g_cfg 被**两个上下文**同时改写：
 *
 *   · 主循环     —— 网口命令（link_poll_all → eth_poll → dispatch_feed），
 *                   以及 USB Host 回调写入真实输入；
 *   · 中断       —— TIM5 的 8K 上报节拍调 state_take_output()；
 *                   USART2/3 的 IDLE 中断收命令；TIM4 的 1ms 节拍。
 *
 * 典型丢失场景（都是"读—改—写"被切开）：
 *
 *   TIM5:  idx = g_inj.queue_dx;          ← 读
 *   ── 主循环插入 ──  g_inj.queue_dx += 40;   ← 刚注入的修正
 *   TIM5:  g_inj.queue_dx = idx - idx;    ← 写回 0 ⇒ 那 40 个计数**没了**
 *
 * 同理 g_real.acc_dx += dx 与 take_output 的 acc_dx = 0 会整段丢掉真实位移，
 * 键盘 6 字节的 keys_copy 与 keys_merge 会撕裂出"幽灵按键"。
 *
 * ★ volatile 治不了这个（它只防"读被缓存"），加锁又不可能在 ISR 里用，
 *   所以用最短的关中断窗口把读—改—写包成原子。
 *
 * ============================================================================
 * 实现与边界
 * ============================================================================
 * CH32V4x7 uses WCH's global interrupt-enable CSR 0x800. irq_guard saves
 * and restores that register, including nested calls. mstatus.MIE alone does
 * not mask the peripheral interrupts on this core.
 *
 * · 主机侧单元测试（非 RISC-V）自动退化为空操作，不影响纯逻辑测试。
 * · 窗口必须**极短**：只包住读—改—写，不要在临界区里做 memcpy 大块、
 *   调用协议栈、擦 Flash 或忙等。
 */

#ifndef __CRIT_H__
#define __CRIT_H__

#include "app_cfg.h"
#include "irq_guard.h"

#if defined(__riscv)

static inline uint32_t crit_enter(void)
{
    return irq_guard_enter();
}

static inline void crit_exit(uint32_t mstatus)
{
    irq_guard_leave(mstatus);
}

#else   /* 主机侧测试：无中断，退化为空操作 */

static inline uint32_t crit_enter(void) { return 0u; }
static inline void     crit_exit(uint32_t s) { (void)s; }

#endif

/* ============================================================================
 * ★★ 判据（2026-10-15 三轮审计写下来，避免"逐个函数凭感觉判断"）
 * ============================================================================
 *  请用临界区的情形：
 *    1) **复合更新**：一次改多个相关字段（例如"开细分 + 步数 + 限幅"三件套），
 *       中断读到一半会看到自相矛盾的状态；
 *    2) **多字节读改写**：u32/结构体/数组的 +=、|=、memcpy（RV32 上是多条访问，
 *       会被切开；packed 结构体尤其危险 —— 见 link_serial.c 的 tx_push）；
 *    3) **"先填后发布"里的发布动作**：把计数/标志放上去的那一下。
 *
 *  可以不用的情形（但要能说清为什么）：
 *    · **单字节写**：RV32 上一条 sb 就是原子的（`g_cfg.rate = x` 这类）；
 *    · **只在单一上下文里跑的代码**：例如 `state_init()` / `dispatch_init()`（上电，
 *      中断还没开），或整个 ETH 收发路径（只从主循环跑，见 link_eth.c）；
 *    · **中断里的代码本身**：本工程没有中断嵌套，中断不可能被主循环打断 ——
 *      只要"主循环侧的写全部在临界区里"，中断侧就是原子的。
 *      但**必须写清唯一调用者**（例如 tick_sched_turbo_silent 只许 state_tick_1ms 调）。
 *
 *  反过来：**绝不允许**在临界区里做 memcpy 大块、调用协议栈、擦 Flash、忙等
 *  （`cfg_store_apply()` 因此不能整体进临界区 —— 它里面有外设重配）。
 *
 * 用法（刻意不做成花哨的宏 —— 临界区最怕"看不见的 return 漏掉退出"）：
 *
 *     uint32_t c = crit_enter();
 *     ...极短的读—改—写...
 *     crit_exit(c);
 */

#endif /* __CRIT_H__ */
