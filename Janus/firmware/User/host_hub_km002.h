/**
 * @file    host_hub_km002.h
 * @brief   ★ 自研补丁：USB HUB 下游设备枚举与轮询
 *
 * ---------------------------------------------------------------------------
 * 为什么需要它（这块板特有的问题）
 * ---------------------------------------------------------------------------
 * 官方 `HOST_KM/app_km.c` 的主机层 `USBH_EnumHubDevice()` 只做两件事：
 * 解析 HUB 描述符、给每个下行口上电（`HUB_PORT_POWER`），然后返回。
 * 它**从不枚举下行口的设备** —— `HUB_Port_PreEnum1` / `HUB_Port_PreEnum2` /
 * `HUB_CheckPortSpeed` / `USBH_EnumHubPortDevice` 这四个函数在整个官方 EVT
 * 里**没有任何调用点**（逐文件核对过），属于"写了一半的死代码"。
 *
 * 而 YD-WCHV4X7-KIT-002 的接线是：
 *
 *     MCU USBHS2 (PB6/PB7) ─→ CH334P HUB ─→ 两个 Type-A 母座 ─→ 真键鼠
 *
 * 真键鼠**一定挂在 HUB 下游**。不补这段，真鼠标键盘永远枚举不到：
 * 灯语、串口协议、网口、注入都能用，但**透传没有输入**。
 *
 * 实现在 `User/host_hub_km002.c`，调用方是 `host_hid_task()`。
 */

#ifndef __HOST_HUB_KM002_H__
#define __HOST_HUB_KM002_H__

#include "app_cfg.h"
#include "usb/usb_host_config.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief 把主机自地址切回 HUB
 *
 * ★ 主机自地址寄存器（USBHSH->DEV_ADDR）= 当前通信目标的地址。
 *   下游设备枚举时会被改成下游设备的地址，跟 HUB 说话前**必须切回来**，
 *   否则请求会打到下游设备上去。这是官方那几个死函数没串起来的主因。
 */
void    host_hub_select(uint8_t usb_port);

/* 主机栈尚无 SPLIT：HS HUB 下发现 FS 设备时，请调用方在本轮结束后重枚举根 HUB。 */
#define HOST_HUB_NEEDS_FULL_SPEED 0xF0u
#if HOST_HUB_NEEDS_FULL_SPEED == ERR_USB_UNKNOWN || HOST_HUB_NEEDS_FULL_SPEED == ERR_SUCCESS
#error "Host fallback event must not alias ordinary vendor task results"
#endif

/**
 * @brief HUB 下行口状态机：端口变化 → 复位 → 枚举下游设备
 *
 * 流程依据 USB 2.0 规范第 11 章：
 *   读 HUB 中断 IN 端点的端口变化位图（bit0 = HUB，bitN = 端口 N）
 *   → get port status → 清 C_PORT_CONNECTION
 *   → set PORT_RESET → 等 C_PORT_RESET → 清 C_PORT_RESET
 *   → ★ 主机自地址归 0（下行口复位是 HUB 做的，不是根口复位）
 *   → USBH_EnumHubPortDevice()（取描述符 / 分配地址 / 取配置 / 设配置）
 *   → 若是 HID 再走 USBH_EnumHidDevice()
 *   → host_hid_on_device() 通知应用层（含 VID/PID，供身份克隆）
 *
 * 重复调用安全：已枚举成功的端口会跳过，不会反复复位。
 */
uint8_t host_hub_task(uint8_t usb_port);

/**
 * @brief 轮询 HUB 下游 HID 设备的 IN 端点，原始报表交给应用层
 *
 * 与官方对根口设备的轮询逻辑一致（按各自 bInterval、键盘处理 LED 回报），
 * 区别是要在下游设备 / HUB 地址之间来回切换。
 */
void    host_hub_hid_poll(uint8_t usb_port);

#ifdef __cplusplus
}
#endif
#endif /* __HOST_HUB_KM002_H__ */
