/**
 * @file    main.c
 * @brief   YD-WCHV4X7-KIT-002 固件主程序
 *
 * 数据流总览（从左到右）：
 *
 *   上位机(Apotheosis)
 *     │ 串口(CH346C→USART2/USART3) 或 网口(UDP)
 *     ▼
 *   link_serial / link_eth ──► proto 解析 ──► dispatch 分发
 *                                                 │
 *                          ┌──────────────────────┴───────────────┐
 *                          ▼                                      ▼
 *                    state.inj_*（注入）                    state.cfg/mask
 *                          │
 *   真键鼠 ──USB2 Host──► state.real_*（真实）──[屏蔽过滤]──┐
 *                                                        ▼
 *                              state_take_output（合并 + 可选细分）
 *                                                        ▼
 *                              dev_hid (TIM5 节拍, 8K) ──USB1 Device──► 被控机
 *
 * 初始化顺序的理由：
 *   时钟 → GPIO → 灯 → 状态 → 分发 → 安全(看门狗) → 链路 → USB → 配置 → 节拍
 *   · 时钟必须最先：USB/ETH 依赖 25MHz HSE，起振失败就不该继续
 *   · 看门狗在链路/USB 之前开：后面任一步卡死都能被复位
 *   · 配置最后加载：它要改链路和 USB 参数，此时各模块已就绪
 *   · 节拍最后启动：避免在初始化未完成时就开始跑周期任务
 */

#include "app_cfg.h"
#include "bsp.h"
#include "led_rgb.h"
#include "safety.h"
#include "state.h"
#include "proto.h"
#include "link.h"
#include "dispatch.h"
#include "dev_hid.h"
#include "host_hid.h"
#include "cfg_store.h"
#include "reset_trace.h"
#include "runtime_perf.h"

/* ============================ 主循环辅助 ============================ */

/** 是否检测到"正在注入"（用于灯语）；用位移队列非空近似
 *  ★ 必须把**直达通道**也算上：CMD_MOVE_RAW 走的是 raw_dx/raw_dy，
 *    漏掉它就会出现"程序正在移动鼠标、灯却显示就绪"。 */
static uint8_t inject_active(void)
{
    return (uint8_t)((g_inj.queue_dx != 0 || g_inj.queue_dy != 0 ||
                      g_inj.raw_dx != 0   || g_inj.raw_dy != 0 ||
                      g_inj.seg_head != g_inj.seg_tail) ? 1u : 0u);
}

/** Fresh, CRC-checked commands only; noise or a historical handshake is not connectivity. */
static uint8_t link_recently_up(void)
{
    uint8_t i;
    for (i = 0; i < LINK_MAX; i++)
    {
        if (g_link[i].enabled && g_link[i].rx.ok_frames != 0u &&
            (uint32_t)(state_now_ms() - g_link[i].last_frame_ms) < 2000u)
        {
            return 1u;
        }
    }
    return 0u;
}

/**
 * @brief 把固件侧"自己动手了"的安全事件告诉上位机
 *
 * 为什么必须报出去：卡键保护/透传兜底会在**没有上位机命令**的情况下
 * 强行松开键或按键。上位机侧维护的是绝对态掩码（只在状态变化时发一条），
 * 若不知道板子已经松过，下一次状态变化会把"仍按下"的掩码又发回来 ——
 * 于是"松了又按"来回抖。报一条事件，上位机就能把本地掩码对齐。
 *
 * 放在主循环里做（不在中断里），且只在计数变化时发。
 */
static void report_guard_trips(void)
{
    static uint8_t inj_seen;
    static uint8_t real_seen;
    uint8_t inj  = state_inj_guard_trips();
    uint8_t real = state_real_guard_trips();

    if (inj != inj_seen)
    {
        inj_seen = inj;
        dispatch_async_event(EVT_INJ_GUARD, inj);
    }
    if (real != real_seen)
    {
        real_seen = real;
        dispatch_async_event(EVT_REAL_GUARD, real);
    }
}

/**
 * @brief 把板子的故障态变化报给上位机
 *
 * 为什么需要：故障以前只有**红灯**能看出来（比如晶振没起振、网口初始化失败、
 * 配置页回读失败）。上位机那一侧只能看到"设备没反应"，排查全靠猜。
 * 现在把故障码推上去，界面可以直接显示"板子故障码 0xE4"。
 *
 * 放在主循环（链路已经就绪）里做，所以**初始化早期**的故障（例如 HSE 起振失败，
 * 那时程序还在 bsp_clock_init 里打转）报不出去 —— 那种情况本来也有专门的红灯慢闪。
 */
static void report_fault_state(void)
{
    static uint8_t last;
    static uint8_t primed;
    uint8_t code = safety_in_fault();

    if (!primed)
    {
        primed = 1u;
        last = code;
        if (code != 0u) { dispatch_async_event(EVT_FAULT, code); }   /* 首轮有故障就报 */
        return;
    }
    if (code != last)
    {
        last = code;
        dispatch_async_event(EVT_FAULT, code);
        link_log("fault state -> %02X", (unsigned)code);
    }
}

/* ============================ main ============================ */

int main(void)
{
    /* 在清除复位标志前留存，串口日志可区分看门狗、软件与上电复位。 */
    uint32_t reset_flags = RCC->RSTSCKR;
    RCC_ClearFlag();

    /* ---- 1) 时钟：HSE 25MHz 是否起振 ---- */
    if (bsp_clock_init() == 0u)
    {
        /* 晶振没起来：USB 和以太网都不可能工作。
         * 红灯慢闪提示硬件问题，不继续初始化。 */
        led_init();
        for (;;)
        {
            led_set(1u, 0u, 0u);
            {
                volatile uint32_t i;
                for (i = 0; i < 3000000u; i++) { __asm__ volatile("nop"); }
            }
            led_set(0u, 0u, 0u);
            {
                volatile uint32_t i;
                for (i = 0; i < 3000000u; i++) { __asm__ volatile("nop"); }
            }
        }
    }

    reset_trace_init();
    runtime_perf_init(SystemCoreClock);

    /* ---- 2) 板级外设 ---- */
    bsp_gpio_init();
    led_init();

    /* ---- 3) 状态与分发 ---- */
    state_init();
    dispatch_init();

    /* ---- 4) 安全（看门狗尽早开，后续任一步卡死都能复位） ----
     * ★ 打开后每一步都必须「喂狗」，否则会被自己复位。
     *   实测教训（2026-10-16 上板）：第 5~8 步 + 主循环第一轮的 USB 主机枚举
     *   （官方栈里全是 Delay_Ms 链）耗时超过看门狗周期，症状是
     *   「设备枚举出来约 0.7s → 复位 → 再枚举」的无限循环。
     *   所以每步之后都喂一次，主循环每轮开头也喂一次。 */
    safety_init();
    safety_feed_watchdog();

    /* ---- 5) 链路：串口 + 网口 ---- */
    link_init_all();
    safety_feed_watchdog();
    link_log("boot reset=%08lX iwdg=%u", (unsigned long)reset_flags,
             (unsigned)((reset_flags & RCC_IWDGRSTF) != 0u));
    reset_trace_report();
    link_log("stage: link ok");

    /* ---- 6) USB：设备口（被控机侧）+ 主机口（真键鼠侧） ---- */
#if CFG_ENABLE_DEV_HID
    dev_hid_init();
    safety_feed_watchdog();
    link_log("stage: dev_hid ok");
#endif
#if CFG_ENABLE_HOST_HID
    host_hid_init();
    safety_feed_watchdog();
    link_log("stage: host_hid ok");
#endif

    /* ---- 7) 加载持久化配置（会改波特率/网络/上报率） ---- */
#if CFG_ENABLE_FLASH_CFG
    cfg_store_apply();
    safety_feed_watchdog();
    link_log("stage: cfg ok");
#endif

    /* ---- 8) 启动节拍（放最后：前面都就绪了再开始跑周期任务） ---- */
    bsp_tick_timer_init();
    safety_feed_watchdog();

    link_log("KM002 fw %04X ready", (unsigned)FW_VERSION);

    /* ============================ 主循环 ============================
     * 约束：
     *   · 不允许任何 delay / 阻塞等待
     *   · 每个函数都必须是非阻塞的
     *   · TIM5 保持周期输出与重试；合适的普通注入命令可在主循环提前准备端点
     *   · 串口有界收包穿插于 Host 轮询；重配置与厂商枚举仍可能耗时较长
     * ============================================================== */
    for (;;)
    {
        /* ★ 每轮开头先喂狗：这一轮里 USB 主机枚举等长阻塞调用会把
         *   Delay_Ms 链跑很久（官方栈），必须给足余量 */
        safety_feed_watchdog();

        /* a) 收：串口 DMA 兜底 + 以太网收包 → 解析 → 分发 */
        reset_trace_stage(0x10u);
        link_poll_all();

        /* a2) 把中断里"只置了标志"的事做完：异步上报 + 被推迟的重活
         *     （USB 软重连的 20ms 忙等、Flash 擦写、改上报率、WCHNET 广播调用）。
         *     它们不能在中断里做：本工程没有中断嵌套，会整段停掉 8K 上报节拍；
         *     而且 WCHNET 协议栈不可重入。 */
        dispatch_task();
        link_poll_fast();

        /* b) 真键鼠：USB Host 轮询与报表解析 */
#if CFG_ENABLE_HOST_HID
        reset_trace_stage(0x20u);
        host_hid_task();
#endif
        link_poll_fast();

        /* c) USB 设备：枚举状态同步与事件上报 */
#if CFG_ENABLE_DEV_HID
        reset_trace_stage(0x30u);
        dev_hid_task();
#endif

        /* d) 推送式回读：真实按键/键盘有变化立刻上报
         *    ★ 架构契约 1.3 —— 回读必须是推送，不能是轮询查询。
         *      上位机的热键线程按 1ms 轮询本地缓存，所以变化必须在
         *      这里立刻发出去，而不是等某个固定周期。 */
        (void)safety_reports_changed();

        /* e) 灯语 */
        led_status_update(link_recently_up(),
                          link_eth_is_linked(),
                          dev_hid_is_enumerated(),
                          inject_active(),
                          safety_in_fault());
        led_task();

        /* f) 把"固件自己动手释放了"与故障态变化报给上位机 */
        report_guard_trips();
        report_fault_state();

        /* g) 喂狗 */
        safety_feed_watchdog();
    }
}
