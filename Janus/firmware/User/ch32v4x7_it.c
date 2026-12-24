/**
 * @file    ch32v4x7_it.c
 * @brief   异常入口（NMI / HardFault）
 *
 * 与官方各 EXAM 目录下的 ch32v4x7_it.c 保持一致的最小实现。
 * 其余中断（USART/TIM/ETH/USB）都在各自模块的 .c 里定义。
 *
 * ★ HardFault 的处理策略：注入类设备在异常状态下**绝不能继续往外发位移**，
 *   所以这里先停火（清注入队列 + 释放注入键），再停下来。
 *   真实输入不受影响，但设备已经不工作了，所以是"停在安全态"。
 */

#include "ch32v4x7_it.h"
#include "safety.h"
#include "state.h"
#include "reset_trace.h"

void NMI_Handler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void NMI_Handler(void)
{
    reset_trace_fault(0xF0u);
    /* 不可屏蔽中断：通常意味着严重的硬件/时钟问题。
     * ★ 这里**只能用 safety_set_fault_quiet()**：异常上下文里不能调 vsnprintf
     *   （栈可能已损坏，会在异常里再触发一次异常）。
     * ★ 置故障之后**直接软复位**，而不是死等看门狗：
     *   复位寄存器写一下就走，是异常上下文里最安全的"恢复"动作；
     *   死等的话，如果看门狗尚未启动（初始化早期），板子会**永久停住**。 */
    safety_set_fault_quiet(0xF0u);
    NVIC_SystemReset();
    for (;;) { }
}

void HardFault_Handler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void HardFault_Handler(void)
{
    reset_trace_fault(0xF1u);
    /* 先停火：不释放真实输入，但保证注入不再继续。
     * 然后再死循环等 IWDG 复位 —— 带着未知状态继续跑对注入设备更危险。 */
    state_inj_panic();
    safety_set_fault_quiet(0xF1u);   /* ★ 异常上下文：只置一个字节，绝不打印 */

    /* ★ 直接软复位（见 NMI_Handler 的说明）：比死等看门狗更快、更确定。
     *   停火已经做过，真实输入不受影响，被控机重新枚举后即可恢复。 */
    NVIC_SystemReset();
    for (;;) { }
}
