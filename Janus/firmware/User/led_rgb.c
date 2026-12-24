/**
 * @file    led_rgb.c
 * @brief   RGB 状态灯实现（非阻塞）
 *
 * 灯语（现场不看电脑就能判断固件状态）：
 *   全灭            —— 初始化中 / 严重故障
 *   蓝闪            —— 等上位机（两条链路都还没收到过任何命令）
 *   黄常亮          —— 链路通了，但 USB 设备口没枚举（被控机没接/枚举失败）
 *   绿常亮          —— 就绪（链路通 + USB 已枚举 + 空闲）
 *   绿快闪          —— 正在注入（有位移在流）
 *   红快闪          —— 故障或断连保护已触发
 */

#include "led_rgb.h"
#include "state.h"   /* state_now_ms() */

/** 当前显示的颜色（0/1 三通道） */
static uint8_t s_r, s_g, s_b;

/** 闪烁相位计数 */
static uint32_t s_phase;

/* ============================ 底层 ============================ */

static void led_write_pin(GPIO_TypeDef *port, uint16_t pin, uint8_t on)
{
#if LED_ACTIVE_LOW
    GPIO_WriteBit(port, pin, on ? Bit_RESET : Bit_SET);
#else
    GPIO_WriteBit(port, pin, on ? Bit_SET : Bit_RESET);
#endif
}

void led_set(uint8_t r, uint8_t g, uint8_t b)
{
    s_r = r ? 1u : 0u;
    s_g = g ? 1u : 0u;
    s_b = b ? 1u : 0u;

    led_write_pin(PIN_LED_R_PORT, PIN_LED_R, s_r);
    led_write_pin(PIN_LED_G_PORT, PIN_LED_G, s_g);
    led_write_pin(PIN_LED_B_PORT, PIN_LED_B, s_b);
}

void led_init(void)
{
    GPIO_InitTypeDef gpio = { 0 };

    RCC_PB2PeriphClockCmd(RCC_PB2Periph_GPIOC, ENABLE);

    gpio.GPIO_Pin   = PIN_LED_R | PIN_LED_G | PIN_LED_B;
    gpio.GPIO_Mode  = GPIO_Mode_Out_PP;
    gpio.GPIO_Speed = GPIO_Speed_Medium;
    GPIO_Init(GPIOC, &gpio);

    s_phase = 0u;
    led_set(0u, 0u, 1u);        /* 上电先亮蓝，表示"正在初始化" */
}

/* ============================ 状态决策 ============================ */

/* 由 led_status_update 写入的目标灯语；led_task 按相位实际驱动。
 *
 * ★ 2026-10-15 二轮审计：原来"正在注入"和"就绪"都是绿**常亮** ——
 *   灯语表里写的"绿闪 = 正在注入"根本没实现（代码注释里也承认了这件事），
 *   于是现场少了一个最有用信号：一眼看不出板子到底在不在动作。
 *   这里拆出"颜色 + 闪烁方式"两个维度，灯语表才真正成立。 */
static uint8_t s_want_r, s_want_g, s_want_b;
static uint8_t s_blink;        /* 0 = 常亮, 1 = 快闪, 2 = 慢闪 */

void led_status_update(uint8_t link_ok, uint8_t eth_ok, uint8_t usb_ok,
                       uint8_t injecting, uint8_t fault)
{
    (void)eth_ok;

    if (fault)
    {
        s_want_r = 1u; s_want_g = 0u; s_want_b = 0u; s_blink = 1u;   /* 红快闪 */
        return;
    }
    if (injecting && usb_ok)
    {
        s_want_r = 0u; s_want_g = 1u; s_want_b = 0u; s_blink = 1u;   /* 绿快闪：正在注入 */
        return;
    }
    if (link_ok && usb_ok)
    {
        s_want_r = 0u; s_want_g = 1u; s_want_b = 0u; s_blink = 0u;   /* 绿常亮：就绪 */
        return;
    }
    if (link_ok && !usb_ok)
    {
        s_want_r = 1u; s_want_g = 1u; s_want_b = 0u; s_blink = 0u;   /* 黄常亮：链路通但没枚举 */
        return;
    }
    s_want_r = 0u; s_want_g = 0u; s_want_b = 1u;     s_blink = 2u;   /* 蓝慢闪：等上位机 */
}

void led_task(void)
{
    static uint32_t last = 0u;
    uint32_t now = state_now_ms();
    uint8_t  on;

    /* 5ms 更新一次，避免高频刷 GPIO */
    if ((uint32_t)(now - last) < 5u)
    {
        return;
    }
    last = now;
    s_phase++;

    /* 闪烁只由 s_blink 决定（颜色由 led_status_update 决定）：
     *   常亮 / 快闪（相位 0..7 亮 5 次 = 40ms 周期）/ 慢闪（0..199 亮 10 次 = 1s 周期）。
     * 全用相位取模实现，不需要额外定时器。 */
    switch (s_blink)
    {
    case 1u:  on = (uint8_t)((s_phase % 8u) < 5u);    break;   /* 快闪 */
    case 2u:  on = (uint8_t)((s_phase % 200u) < 10u); break;   /* 慢闪 */
    default:  on = 1u;                                break;   /* 常亮 */
    }

    led_set((uint8_t)(s_want_r & on),
            (uint8_t)(s_want_g & on),
            (uint8_t)(s_want_b & on));
}
