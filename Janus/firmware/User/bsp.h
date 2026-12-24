/**
 * @file    bsp.h
 * @brief   板级支持：时钟、GPIO、1ms 节拍
 */

#ifndef __BSP_H__
#define __BSP_H__

#include "app_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 检查 HSE 25MHz 起振并初始化系统时钟；失败置故障（数据手册要求：
 *  以太网/高速USB 不能用 HSI，必须外部晶体） */
uint8_t bsp_clock_init(void);

void     bsp_gpio_init(void);

/** TIM4：100us 一拍，每 10 拍调一次 state_tick_1ms() 与 dispatch_tick_1ms() */
void     bsp_tick_timer_init(void);

uint32_t bsp_millis(void);
uint32_t bsp_micros(void);

/** PA7 用户按键（低有效，带消抖）。高 4 位保留 */
uint8_t  bsp_key_pressed(void);

/** 芯片唯一 ID（设备序列号用） */
void     bsp_uid(uint32_t uid[3]);

#ifdef __cplusplus
}
#endif
#endif /* __BSP_H__ */
