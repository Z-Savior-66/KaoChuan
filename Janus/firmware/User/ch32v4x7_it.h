/**
 * @file    ch32v4x7_it.h
 * @brief   本工程的中断服务声明
 *
 * 各模块自己在 .c 里定义中断函数（并用
 * `__attribute__((interrupt("WCH-Interrupt-fast")))` 标注），
 * 这里只集中声明，便于查漏：
 *
 *   link_serial.c : USART2_IRQHandler      —— CH346C 通道 A（主控制链路）
 *                   USART3_IRQHandler      —— CH346C 通道 B（副链路 / 日志）
 *   link_eth.c    : TIM2_IRQHandler        —— WCHNET 协议栈时基
 *   bsp.c         : TIM4_IRQHandler        —— 1ms 系统节拍
 *   dev_hid.c     : TIM5_IRQHandler        —— HID 上报节拍（8K = 125us）
 *   ch32v4x7_it.c : NMI_Handler / HardFault_Handler
 *
 * 注意 USB 的中断不在这里列出：
 *   设备栈的 USBHS_IRQHandler 与主机栈的 USBHSH_IRQHandler
 *   由官方栈文件自己定义，其展开后的真实向量名由
 *   User/usb_hs_select.h 决定（USBHS1_IRQHandler / USBHS2_IRQHandler）。
 */

#ifndef __CH32V4x7_IT_H
#define __CH32V4x7_IT_H

#include "debug.h"

/// 以下中断函数都在各自的模块里定义，这里集中登记
extern void USART2_IRQHandler(void);    /* link_serial.c  UART_CTL */
extern void USART3_IRQHandler(void);    /* link_serial.c  UART_AUX */
extern void TIM2_IRQHandler(void);      /* link_eth.c     WCHNET 时基 */
extern void TIM4_IRQHandler(void);      /* bsp.c          1ms 节拍 */
extern void TIM5_IRQHandler(void);      /* dev_hid.c      HID 上报节拍 */

#endif /* __CH32V4x7_IT_H */
