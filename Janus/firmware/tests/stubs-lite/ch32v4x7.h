/*
 * 单元测试专用最小桩（stubs-lite）
 *
 * 用在哪：只测**纯逻辑**模块（proto.c / state.c / hid_report_map.c）时。
 * 这三个模块不碰任何寄存器，只需要整型定义，所以这份桩让单元测试
 * **完全自包含** —— 没有 WCH 官方 EVT 包的机器也能跑。
 *
 * 为什么另开一个目录，而不是和 tests/stubs 混用：
 *   tests/stubs 是给"全量语法检查"用的，那里必须用**官方真实头文件**
 *   （见 tests/check_syntax.sh）。如果往那儿放一份空的 ch32v4x7.h，
 *   它会遮蔽真头，导致大量假错误 —— 本项目曾因此误判过一轮。
 *
 *   两套用途、两套桩，互不干扰：
 *     sh tests/run.sh            → 单元测试用 stubs-lite（自包含）
 *     sh tests/check_syntax.sh   → 语法检查用真头 + stubs（需官方包）
 */
#ifndef __LITE_STUB_CH32V4X7_H__
#define __LITE_STUB_CH32V4X7_H__
#include <stdint.h>
#include <stddef.h>

/* ---------------------------------------------------------------------------
 * 极少量外设寄存器 API 的空实现（2026-10-15 加）。
 *
 * 为什么放在这里而不是另开文件：safety.c 这类模块 include 的是
 * app_cfg.h → ch32v4x7.h，声明必须在这个 TU 里可见。
 * 全是 static inline 空操作，对其它测试 TU 无副作用
 * （static inline 未被使用不会触发 -Wunused-function）。
 * ------------------------------------------------------------------------- */
/* ---- GPIO / RCC 的最小桩（给 led_rgb.c 这类"只翻 IO + 相位计数"的模块用） ---- */
typedef struct { int dummy; } GPIO_TypeDef;
typedef struct { uint32_t GPIO_Pin; int GPIO_Mode; int GPIO_Speed; } GPIO_InitTypeDef;
#define GPIOA  ((GPIO_TypeDef *)0x40010800)
#define GPIOB  ((GPIO_TypeDef *)0x40010C00)
#define GPIOC  ((GPIO_TypeDef *)0x40011000)
#define GPIO_Pin_13  0x2000u
#define GPIO_Pin_14  0x4000u
#define GPIO_Pin_15  0x8000u
#define GPIO_Mode_Out_PP   1
#define GPIO_Mode_IPU      2
#define GPIO_Speed_Medium  3
#define GPIO_Speed_High    4
#define ENABLE  1
#define DISABLE 0
#define Bit_RESET 0
#define Bit_SET   1
#define RCC_PB2Periph_GPIOC 0x10u
#define RCC_PB2Periph_GPIOA 0x04u
static inline void GPIO_Init(GPIO_TypeDef *p, GPIO_InitTypeDef *g) { (void)p; (void)g; }
static inline void RCC_PB2PeriphClockCmd(uint32_t v, int e) { (void)v; (void)e; }
/* 供测试观察"灯现在是什么状态" */
extern int stub_gpio_level[3];   /* R, G, B：1 = 亮 */
#define GPIO_WriteBit(port, pin, val) stub_gpio_write((port), (pin), (val))
static inline void stub_gpio_write(GPIO_TypeDef *port, uint16_t pin, int val) {
    (void)port;
    if (pin == 0x2000u) { stub_gpio_level[0] = (val == Bit_SET) ? 1 : 0; }
    if (pin == 0x4000u) { stub_gpio_level[1] = (val == Bit_SET) ? 1 : 0; }
    if (pin == 0x8000u) { stub_gpio_level[2] = (val == Bit_SET) ? 1 : 0; }
}

#define IWDG_WriteAccess_Enable     0x5555u
#define IWDG_Prescaler_64           4u
static inline void IWDG_WriteAccessCmd(uint16_t v) { (void)v; }
static inline void IWDG_SetPrescaler(uint8_t v)    { (void)v; }
static inline void IWDG_SetReload(uint16_t v)      { (void)v; }
static inline void IWDG_ReloadCounter(void)        { }
static inline void IWDG_Enable(void)               { }
static inline void NVIC_SystemReset(void)          { }

#endif
