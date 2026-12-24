#ifndef JANUS_IRQ_GUARD_H
#define JANUS_IRQ_GUARD_H
#include <stdint.h>
static inline uint32_t irq_guard_enter(void)
{
#ifdef __riscv
    uint32_t saved;
    __asm__ volatile ("csrrc %0, 0x800, %1" : "=r"(saved) : "r"(0x88u) : "memory");
    return saved;
#else
    return 0u;
#endif
}
static inline void irq_guard_leave(uint32_t saved)
{
#ifdef __riscv
    __asm__ volatile ("csrw 0x800, %0" : : "r"(saved) : "memory");
#else
    (void)saved;
#endif
}
#endif
