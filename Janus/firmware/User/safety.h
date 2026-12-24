/**
 * @file    safety.h
 * @brief   安全、看门狗与运行统计
 */

#ifndef __SAFETY_H__
#define __SAFETY_H__

#include "app_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

void     safety_init(void);
void     safety_feed_watchdog(void);
void     safety_clear_fault(void);

/** 置故障但不打印 —— 只允许在 NMI / HardFault 这类异常上下文里使用（见 safety.c 的说明） */
void     safety_set_fault_quiet(uint8_t code);

/** 清掉"操作性"故障 0xE6（主机栈自愈成功后调用）；硬件/自检故障保持锁存 */
void     safety_clear_operational_fault(void);
void     safety_set_fault(uint8_t code);
uint8_t  safety_in_fault(void);
void     safety_reboot(void);

/** 对比真实按键/键盘状态与上次快照；有变化返回 1（推送式回读的触发点） */
uint8_t  safety_reports_changed(void);

/* ---- 统计 ---- */
void     safety_stat_inc_hid_tick(void);
void     safety_stat_inc_inj_sent(uint32_t n);
void     safety_stat_inc_real_sent(uint32_t n);
void     safety_stat_inc_kbd_sent(uint32_t n);
uint32_t safety_stat_hid_ticks(void);
uint32_t safety_stat_inj_sent(void);
uint32_t safety_stat_real_sent(void);
uint32_t safety_stat_kbd_sent(void);

#ifdef __cplusplus
}
#endif
#endif /* __SAFETY_H__ */
