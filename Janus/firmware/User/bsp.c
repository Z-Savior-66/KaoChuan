/**
 * @file    bsp.c
 * @brief   板级支持实现
 */

#include "bsp.h"
#include "irq_guard.h"
#include "safety.h"
#include "dispatch.h"
#include <string.h>

void link_log(const char *fmt, ...);
void state_tick_1ms(void);
void dispatch_tick_1ms(void);

/* ============================ 时钟 ============================ */

static volatile uint32_t s_ms;
static volatile uint16_t s_sub;       /* 100us 计数，满 10 → 1ms */

uint8_t bsp_clock_init(void)
{
    /* SystemInit（官方 system_ch32v4x7.c）已在启动代码里调用，
     * 使用 SYSCLK_400MHz_HCLK_200MHz_HSE 的配置。
     * 这里做两件事：确认 HSE 真的起振；把频率变量刷新。 */
    volatile uint32_t timeout;

    RCC_PB1PeriphClockCmd(RCC_PB1Periph_PWR | RCC_PB1Periph_BKP, ENABLE);

    /* 等 HSE 就绪 —— 数据手册明确：以太网或高速 USB 应用不支持 HSI，
     * 通常需要使用外部晶体 HSE。所以这里不许静默回退。 */
    timeout = 0x0FFFFFFFu;
    while ((RCC->CTLR & RCC_HSERDY) == 0)
    {
        if (--timeout == 0u)
        {
            /* 晶振未起振：硬件问题（板上 X2 是 25MHz）。
             * 此时绝不能继续跑（USB/ETH 都会错），置故障并返回 0。 */
            safety_set_fault(0xE1u);
            return 0u;
        }
    }

    SystemCoreClockUpdate();
    /* USB 主机栈的 Delay_Ms/Delay_Us 使用 debug.c 的静态分频系数。
     * 必须在刷新时钟后、启用 USB 前初始化；否则系数为 0，枚举延时失效。 */
    Delay_Init();
    s_ms = 0u;
    s_sub = 0u;

    link_log("core %u Hz", (unsigned)SystemCoreClock);
    return 1u;
}

/* ============================ GPIO ============================ */

void bsp_gpio_init(void)
{
    GPIO_InitTypeDef gpio = { 0 };

    RCC_PB2PeriphClockCmd(RCC_PB2Periph_GPIOA, ENABLE);

    /* 用户按键 PA7：上拉输入（板上已有 R13 10k 上拉，这里再开内部上拉做冗余） */
    gpio.GPIO_Pin  = PIN_KEY_USER;
    gpio.GPIO_Mode = GPIO_Mode_IPU;
    GPIO_Init(PIN_KEY_USER_PORT, &gpio);

    /* 网口指示灯 PA4/PA5：推挽输出（由 ETH 驱动/指示灯逻辑使用） */
    gpio.GPIO_Pin   = PIN_ETH_LED1 | PIN_ETH_LED2;
    gpio.GPIO_Mode  = GPIO_Mode_Out_PP;
    gpio.GPIO_Speed = GPIO_Speed_Medium;
    GPIO_Init(PIN_ETH_LED1_PORT, &gpio);
    GPIO_ResetBits(PIN_ETH_LED1_PORT, PIN_ETH_LED1 | PIN_ETH_LED2);
}

/* ============================ 1ms 节拍 ============================ */

/**
 * TIM4 时钟：与 TIM5 同取自 APB1 域。分频到 1MHz（1us/tick），
 * ARR = 100-1 → 100us 中断一次。
 *
 * ★ 优先级设为【最低】：TIM5（HID 上报）和 USART/USB 都排在它前面。
 *   节拍只做超时管理、断连保护，晚几十微秒完全无影响。
 *
 * ⚠ 注意实际语义：本芯片默认没有抢占优先级（CSR 0x804 bit[3:2] = 0），
 *   这个数值只决定"同时挂起时谁先执行"，并不产生抢占关系 ——
 *   所以本函数里同样不许做重活。见 dispatch.h 的说明。
 */
void bsp_tick_timer_init(void)
{
    RCC_ClocksTypeDef clk;
    TIM_TimeBaseInitTypeDef tb;
    uint32_t timer_clk;

    RCC_PB1PeriphClockCmd(RCC_PB1Periph_TIM4, ENABLE);
    RCC_GetClocksFreq(&clk);
    timer_clk = clk.PCLK1_Frequency;
    if ((RCC->CFGR0 & RCC_PPRE1) != RCC_PPRE1_DIV1)
    {
        timer_clk *= 2u;
    }

    memset(&tb, 0, sizeof(tb));
    tb.TIM_Prescaler     = (uint16_t)(timer_clk / 1000000u - 1u);
    tb.TIM_Period        = 100u - 1u;               /* 100us */
    tb.TIM_ClockDivision = TIM_CKD_DIV1;
    tb.TIM_CounterMode   = TIM_CounterMode_Up;
    TIM_TimeBaseInit(TIM4, &tb);

    TIM_ClearITPendingBit(TIM4, TIM_IT_Update);
    TIM_ITConfig(TIM4, TIM_IT_Update, ENABLE);

    NVIC_SetPriority(TIM4_IRQn, 15u);               /* 最低优先级 */
    NVIC_EnableIRQ(TIM4_IRQn);

    TIM_Cmd(TIM4, ENABLE);
}

void TIM4_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void TIM4_IRQHandler(void)
{
    if (TIM_GetITStatus(TIM4, TIM_IT_Update) != RESET)
    {
        TIM_ClearITPendingBit(TIM4, TIM_IT_Update);

        if (++s_sub >= 10u)
        {
            s_sub = 0u;
            s_ms++;

            /* 1ms 任务：只做轻量记账，重活留给主循环 */
            {
                uint32_t irq_state = irq_guard_enter();
                state_tick_1ms();
                dispatch_tick_1ms();
                irq_guard_leave(irq_state);
            }
        }
    }
}

uint32_t bsp_millis(void)
{
    return s_ms;
}

uint32_t bsp_micros(void)
{
    /* 100us 粒度足够本固件所有超时判断；
     * 需要更高精度时读 TIM4 计数器补足。 */
    return s_ms * 1000u + (uint32_t)s_sub * 100u;
}

/* ============================ 按键 ============================ */

uint8_t bsp_key_pressed(void)
{
    /* 简单消抖：连续 3 次采样一致才认。调用频率很低（主循环），够用。 */
    static uint8_t hist = 0u;
    uint8_t now = (GPIO_ReadInputDataBit(PIN_KEY_USER_PORT, PIN_KEY_USER) == Bit_RESET)
                  ? 1u : 0u;

    hist = (uint8_t)((hist << 1) | now);
    return (uint8_t)((hist & 0x07u) == 0x07u);
}

/* ============================ UID ============================ */

void bsp_uid(uint32_t uid[3])
{
    uid[0] = *(volatile uint32_t *)0x1FFFF7E8u;
    uid[1] = *(volatile uint32_t *)0x1FFFF7ECu;
    uid[2] = *(volatile uint32_t *)0x1FFFF7F0u;
}
