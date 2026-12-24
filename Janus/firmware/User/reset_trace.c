#include "reset_trace.h"
#include "link.h"

static uint8_t s_ready;
static uint16_t s_old_stage, s_old_fault;
static uint32_t s_old_pc, s_old_cause, s_old_value;

static uint32_t read_pair(uint16_t low, uint16_t high)
{
    return BKP_ReadBackupRegister(low) |
           ((uint32_t)BKP_ReadBackupRegister(high) << 16);
}

static void write_pair(uint16_t low, uint16_t high, uint32_t value)
{
    BKP_WriteBackupRegister(low, (uint16_t)value);
    BKP_WriteBackupRegister(high, (uint16_t)(value >> 16));
}

void reset_trace_init(void)
{
    RCC_PB1PeriphClockCmd(RCC_PB1Periph_PWR | RCC_PB1Periph_BKP, ENABLE);
    PWR_BackupAccessCmd(ENABLE);
    if (BKP_ReadBackupRegister(BKP_DR10) == 0x4A52u)
    {
        s_old_stage = BKP_ReadBackupRegister(BKP_DR1);
        s_old_fault = BKP_ReadBackupRegister(BKP_DR2);
        s_old_pc = read_pair(BKP_DR3, BKP_DR4);
        s_old_cause = read_pair(BKP_DR5, BKP_DR6);
        s_old_value = read_pair(BKP_DR7, BKP_DR8);
    }
    BKP_WriteBackupRegister(BKP_DR10, 0x4A52u);
    BKP_WriteBackupRegister(BKP_DR1, 1u);
    BKP_WriteBackupRegister(BKP_DR2, 0u);
    write_pair(BKP_DR3, BKP_DR4, 0u);
    write_pair(BKP_DR5, BKP_DR6, 0u);
    write_pair(BKP_DR7, BKP_DR8, 0u);
    s_ready = 1u;
}

void reset_trace_report(void)
{
    link_log("prev stage=%04X fault=%04X pc=%08lX cause=%08lX value=%08lX",
             (unsigned)s_old_stage, (unsigned)s_old_fault,
             (unsigned long)s_old_pc, (unsigned long)s_old_cause,
             (unsigned long)s_old_value);
}

uint16_t reset_trace_stage(uint16_t stage)
{
    uint16_t old = 0u;
    if (s_ready)
    {
        old = BKP_ReadBackupRegister(BKP_DR1);
        BKP_WriteBackupRegister(BKP_DR1, stage);
    }
    return old;
}

void reset_trace_fault(uint16_t reason)
{
    uint32_t pc, cause, value;
    __asm__ volatile ("csrr %0, mepc" : "=r"(pc));
    __asm__ volatile ("csrr %0, mcause" : "=r"(cause));
    __asm__ volatile ("csrr %0, mtval" : "=r"(value));
    if (!s_ready) { return; }
    BKP_WriteBackupRegister(BKP_DR2, reason);
    write_pair(BKP_DR3, BKP_DR4, pc);
    write_pair(BKP_DR5, BKP_DR6, cause);
    write_pair(BKP_DR7, BKP_DR8, value);
}
