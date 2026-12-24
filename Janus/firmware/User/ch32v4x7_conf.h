/**
 * @file    ch32v4x7_conf.h
 * @brief   外设库聚合头（**本工程自备**，不在官方库里）
 *
 * 说明：
 *   官方 SRC/Peripheral/inc/ch32v4x7.h 在最末尾（第 6207 行）写了
 *       #include "ch32v4x7_conf.h"
 *   所以只要包含 ch32v4x7.h，就会连带把所有外设头拉进来。
 *   而 ch32v4x7_conf.h 本身**不由库提供** —— 每个工程自己放一份
 *   （官方每个 EXAM 目录下都有一份，内容基本相同）。
 *
 * 本文件就是 KM002 工程的那一份。少了它会在包含 ch32v4x7.h 时报
 *   fatal error: 'ch32v4x7_conf.h' file not found
 */

#ifndef __CH32V4x7_CONF_H
#define __CH32V4x7_CONF_H

/* ---- 本项目用到的外设 ---- */
#include "ch32v4x7_gpio.h"      /* RGB 灯、按键、网口灯、UART/CTS/RTS 复用 */
#include "ch32v4x7_rcc.h"       /* 时钟树、PB1/PB2/HB 时钟使能 */
#include "ch32v4x7_usart.h"     /* USART2 / USART3（CH346C 两条链路） */
#include "ch32v4x7_dma.h"       /* 串口 RX 循环 DMA / TX */
#include "ch32v4x7_tim.h"       /* TIM2 时基、TIM4 1ms 节拍、TIM5 HID 上报节拍 */
#include "ch32v4x7_flash.h"     /* 配置持久化 */
#include "ch32v4x7_iwdg.h"      /* 独立看门狗 */
#include "ch32v4x7_eth.h"       /* 内置 MAC + 10/100M PHY */
#include "ch32v4x7_usb.h"       /* USBHS1(Device) / USBHS2(Host) 寄存器定义 */
#include "ch32v4x7_exti.h"      /* USBHS 的 EXTI 唤醒线 */
#include "ch32v4x7_pwr.h"       /* 低功耗与备份域（HSE 校验时用到） */
#include "ch32v4x7_bkp.h"
#include "ch32v4x7_dbgmcu.h"    /* 调试与芯片 ID */

/* ---- 其余外设头：保持与官方一致地全量引入 ----
 * 本项目暂不使用，但保留可以让外设库完整可用，
 * 也避免以后加功能时因为少一个头而编译不过。 */
#include "ch32v4x7_adc.h"
#include "ch32v4x7_argb.h"
#include "ch32v4x7_can.h"
#include "ch32v4x7_crc.h"
#include "ch32v4x7_dac.h"
#include "ch32v4x7_dvp.h"
#include "ch32v4x7_fsmc.h"
#include "ch32v4x7_i2c.h"
#include "ch32v4x7_i3c.h"
#include "ch32v4x7_ltdc.h"
#include "ch32v4x7_opa.h"
#include "ch32v4x7_psram.h"
#include "ch32v4x7_rng.h"
#include "ch32v4x7_rtc.h"
#include "ch32v4x7_sdio.h"
#include "ch32v4x7_spi.h"
#include "ch32v4x7_wwdg.h"

/* ---- 本工程的中断声明 ---- */
#include "ch32v4x7_it.h"

#endif /* __CH32V4x7_CONF_H */
