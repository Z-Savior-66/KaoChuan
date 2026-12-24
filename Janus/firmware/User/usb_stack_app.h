/**
 * @file    usb_stack_app.h
 * @brief   vendor USB 栈 ↔ 本工程应用层 的最小接口
 *
 * 官方的 ch32v407_usbhs_device.c（取自 CompositeKM 例程）原本通过
 *     #include "usbd_composite_km.h"
 * 拿到两个**属于应用层**的符号。本工程按 docs/06 §3.5 把那个 demo 头去掉，
 * 改由本文件声明、由 dev_hid.c 实现。
 *
 * 只有这两个符号 —— 说明 vendor 的设备栈对应用层的耦合非常小，
 * 这是能把它直接拿来用的前提。
 */

#ifndef __USB_STACK_APP_H__
#define __USB_STACK_APP_H__

#include "app_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * 被控机下发的键盘 LED 状态（HID Output 报表）。
 * bit0 NumLock / bit1 CapsLock / bit2 ScrollLock / bit3 Compose / bit4 Kana
 * 由 dev_hid.c 定义并维护。
 */
extern volatile uint8_t KB_LED_Cur_Status;

/**
 * 低功耗进出操作。
 * 本固件是低延迟实时注入设备，**不进入低功耗**（睡眠会带来不可预测的
 * 唤醒延迟，且唤醒期间 HID 不工作），因此空实现。由 dev_hid.c 定义。
 */
void MCU_Sleep_Wakeup_Operate(void);

#ifdef __cplusplus
}
#endif
#endif /* __USB_STACK_APP_H__ */
