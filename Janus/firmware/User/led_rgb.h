/**
 * @file    led_rgb.h
 * @brief   RGB 状态灯（XL-1615RGBC-RF，共阳，低电平点亮）
 */

#ifndef __LED_RGB_H__
#define __LED_RGB_H__

#include "app_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

void led_init(void);
void led_set(uint8_t r, uint8_t g, uint8_t b);
void led_task(void);

/**
 * @brief  根据运行状态决定灯语（内部决策 + 非阻塞闪烁）
 * @param  link_ok  至少一条链路收到过命令
 * @param  eth_ok   以太网 PHY 已 link
 * @param  usb_ok   设备口已枚举
 * @param  injecting 当前有注入位移在流
 * @param  fault    故障标志
 */
void led_status_update(uint8_t link_ok, uint8_t eth_ok, uint8_t usb_ok,
                       uint8_t injecting, uint8_t fault);

#ifdef __cplusplus
}
#endif
#endif /* __LED_RGB_H__ */
