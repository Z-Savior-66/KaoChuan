/**
 * @file    dev_hid.c
 * @brief   USB 设备输出层实现
 *
 * 端点用法（与 usb_desc.c 的双接口布局一致）：
 *   EP1 IN → 键盘报表 8 字节（mod, reserved, keys[6]）
 *   EP2 IN → 鼠标报表 4 字节（buttons, dx, dy, wheel）
 *
 * 发送手法照官方 USBHS/Device/CompositeKM/User/usbd_compostie_km.c：
 *   1. 检查端点是否处于 NAK（空闲）
 *   2. memcpy 到 USBHSD_UEP_TXBUF(n)
 *   3. 写 USBHSD->UEPn_TX_LEN
 *   4. 把 UEPn_TX_CTRL 的响应位改成 ACK
 * 只有第 1 步判断为 NAK 时才写，否则会覆盖正在发送的数据。
 */

#include "dev_hid.h"
#include "state.h"
#include "usb_desc.h"
#include "dispatch.h"
#include "usb/ch32v407_usbhs_device.h"
#include "host_hid.h"
#include "hid_output.h"
#include "hid_cadence.h"
#include "runtime_perf.h"
#include "clone_stream.h"
#include "clone_usb_host.h"
#include "clone_control.h"
#include "clone_out.h"
#include "clone_source.h"
#include "hid_report_map.h"   /* 克隆生效时按真设备布局合成鼠标报表 */
#include "crit.h"             /* 端点清单的发布/快照要原子（见 dev_hid_arm_endpoints 的说明） */
#include <string.h>

/* ---- 由别的模块提供 ---- */
void link_log(const char *fmt, ...);
void safety_stat_inc_hid_tick(void);
void safety_stat_inc_inj_sent(uint32_t n);
void safety_stat_inc_real_sent(uint32_t n);
void safety_stat_inc_kbd_sent(uint32_t n);

/* ============================ 内部状态 ============================ */

static uint8_t  s_rate      = HID_RATE_DEFAULT;
static uint16_t s_interval  = HID_INTERVAL_8K;
static uint8_t  s_enum      = 0u;
/* Mode/profile changes must never submit a new report to old USB endpoints. */
static volatile uint8_t s_reconfigure_pending;
static volatile uint32_t s_usb_setup_count, s_usb_reset_count;
static volatile uint8_t s_usb_last_setup[8];
static uint32_t s_usb_wait_since;
static uint8_t s_usb_wait_state;

/** 上一周期的报表，用于判断"是否有注入/透传位移" */
static uint8_t  s_last_btn  = 0u;
static hid_output_t s_output;
static uint8_t s_gp_config[GP_CONFIG_BYTES],s_gp_device[18],s_gp_descriptor[49];
static gp_mapper_t s_gp_mapper;
static uint8_t s_gp_feedback[3];
uint8_t dev_hid_gamepad_set(const uint8_t *config,uint16_t length)
{
    uint8_t decoded[GP_CONFIG_BYTES];uint32_t cs;if(!gp_decode(config,length,decoded))return 0;
    cs=crit_enter();memcpy(s_gp_config,decoded,GP_CONFIG_BYTES);
    if(dev_hid_get_mode()==MODE_GAMEPAD){
        s_reconfigure_pending=1;s_enum=0;
        gp_descriptors(gp_model_id(decoded),s_gp_device,s_gp_descriptor);
    }
    memset(&s_gp_mapper,0,sizeof(s_gp_mapper));crit_exit(cs);return 1;
}
void dev_hid_gamepad_get(uint8_t config[GP_CONFIG_BYTES])
{uint32_t cs=crit_enter();memcpy(config,s_gp_config,GP_CONFIG_BYTES);crit_exit(cs);}
uint8_t dev_hid_gamepad_layout(void)
{uint32_t cs=crit_enter();uint8_t value=dev_hid_get_mode()==MODE_GAMEPAD?(uint8_t)(1u|(s_gp_mapper.swapped?2u:0u)):0u;crit_exit(cs);return value;}
uint8_t dev_hid_gamepad_delay_set(const uint8_t *data,uint16_t length)
{uint32_t cs;if(length!=2u || ((uint16_t)data[0]|((uint16_t)data[1]<<8))>5000u)return 0;
 cs=crit_enter();for(unsigned i=0;i<GP_SWAP_DELAY_COUNT;i++)memcpy(s_gp_config+GP_SWAP_DELAY+2*i,data,2);s_gp_mapper.swap_pending=0;crit_exit(cs);return 1;}
uint8_t dev_hid_gamepad_controls_set(const uint8_t *data,uint16_t length)
{uint32_t cs;if(length!=GP_CONTROLS_BYTES || !gp_controls_valid(data))return 0;
 cs=crit_enter();memcpy(s_gp_config+GP_CONTROLS,data,GP_CONTROLS_BYTES);s_gp_mapper.swap_pending=0;crit_exit(cs);return 1;}
uint8_t dev_hid_gamepad_delays_set(const uint8_t *data,uint16_t length)
{uint32_t cs;if(length!=GP_SWAP_DELAY_BYTES || !gp_switch_delays_valid(data))return 0;
 cs=crit_enter();memcpy(s_gp_config+GP_SWAP_DELAY,data,GP_SWAP_DELAY_BYTES);s_gp_mapper.swap_pending=0;crit_exit(cs);return 1;}
uint8_t dev_hid_gamepad_inputs_set(const uint8_t *data,uint16_t length)
{uint32_t cs;if(length!=GP_INPUT_EXTENSION_BYTES || !gp_input_extension_valid(data))return 0;
 cs=crit_enter();memcpy(s_gp_config+GP_SWITCH_INPUTS,data,GP_INPUT_EXTENSION_BYTES);s_gp_mapper.swap_held=0;s_gp_mapper.swap_pending=0;crit_exit(cs);return 1;}
uint8_t dev_hid_gamepad_response_set(const uint8_t *response,uint16_t length)
{
    uint32_t cs;if(length!=GP_RESPONSE_BYTES || !gp_response_valid(response))return 0;
    cs=crit_enter();memcpy(s_gp_config+GP_SWITCHED_RESPONSE,response,GP_RESPONSE_BYTES);
    if(s_gp_mapper.swapped){s_gp_mapper.rx=s_gp_mapper.ry=0;s_gp_mapper.mouse_started=0;}
    crit_exit(cs);return 1;
}


/** 键盘报表上次没发出去 → 下一拍重发（否则会丢那一次变化 = 卡键） */
static uint8_t  s_kbd_retry = 0u;

/* ---- 设备身份克隆的状态（声明在 emit 之前：emit 要按它决定报表格式）---- */
static clone_ctx_t s_clone;
static uint8_t     s_clone_on = 0u;
static uint8_t s_source_device=255;
static uint32_t s_source_generation,s_source_attempt;
static uint8_t s_source_speed=2;
static uint8_t s_serial_index=255;
static uint8_t s_clone_failure;
static uint8_t s_ep_in[7][512] __attribute__((aligned(4)));
static uint8_t s_ep_out[7][512] __attribute__((aligned(4)));
static uint8_t s_ep_tx_toggle;
static uint8_t s_ep_rx_toggle;
/* ★ 1 = 正在重建克隆。
 *   描述符 getter 是在 **USB 设备中断**（EP0 请求）里被调用的，而重建在主循环里做。
 *   没有这个标志时，"先改内容、后清标志"的写法会让中断读到**半新半旧**的描述符
 *   （例如设备描述符已经换成自带、配置描述符还是上一份克隆的）—— 被控机就会以
 *   一份自相矛盾的描述符枚举，轻则认不出，重则枚举失败。
 *   见 dev_hid_build_clone() 里的发布顺序说明。 */
static volatile uint8_t s_clone_busy = 0u;

/* 克隆生效时"我们该按什么格式发报表"（见 dev_hid_build_clone 的 4.5 节）：
 *   · s_clone_map_valid: 鼠标按真设备的布局合成（否则用自带 4 字节）
 *   · 键盘：boot 形状 + 可能的 Report ID 前缀 */
/* ---- "要配置哪些端点"的发布副本 ----
 * ★ 为什么单独存一份、而不是让中断里直接读 s_clone：
 *   配置端点这件事**会在 USB 中断里发生**（总线复位后厂商栈会重设端点，
 *   见 USBHS_Device_Endp_Init），而 s_clone 是主循环在改写的。
 *   所以主循环算好一小份快照、原子发布；中断只读这份（见发布顺序说明）。 */
/* ---- 工作模式（性能 / 透传）----
 * s_mode 决定三件事：端点与间隔是否保真、序列号是否保真、模板缺键盘接口时补不补。
 * s_eff_interval 是 TIM5（输出节拍）**实际**用的间隔：
 *   性能模式 = 我们自己的档位（8K → 1）；透传模式 = 真设备声明的值（跟随它）。 */
static uint8_t  s_mode = MODE_DEFAULT;
static uint8_t  s_eff_interval = HID_INTERVAL_8K;

static clone_arm_t     s_arm[8];

/* ★★ "生效端点号"：**不能写死 EP1/EP2**。
 *   透传模式下端点地址是保真的 —— 真鼠标用的可能是 0x83、键盘可能是 0x81，
 *   发数据时必须用**真设备那套号**，否则我们发的报表落在没被声明的端点上，
 *   被控机根本不会来取（表现：鼠标完全不动）。 */
static uint8_t  s_mouse_ep = CLONE_EP_MOUSE_IN;   /* 默认 = 自带布局 */
static uint8_t  s_kbd_ep   = CLONE_EP_KBD_IN;
static volatile uint8_t s_arm_count = 0u;

static hid_mouse_map_t s_clone_map;
static uint8_t         s_clone_map_valid = 0u;
static uint8_t         s_clone_kbd_uses_rid = 0u;
static uint8_t         s_clone_kbd_rid = 0u;



/* ============================================================================
 * 供官方 USB 设备栈引用的 app 层符号
 * ============================================================================
 * 官方的 ch32v407_usbhs_device.c（取自 CompositeKM 例程）通过
 *   #include "usbd_composite_km.h"
 * 引用了两个**属于应用层**的符号：
 *     KB_LED_Cur_Status        被控机下发的键盘 LED 状态（CapsLock/NumLock 等）
 *     MCU_Sleep_Wakeup_Operate 低功耗进出操作
 *
 * 本固件不引入官方 demo 文件（那个 demo 是"用物理按键模拟键鼠"的玩具），
 * 所以由本模块提供这两个符号，并在集成时删掉官方的
 * #include "usbd_composite_km.h"（见 docs/06 §3.5）。
 */

/** 被控机下发的键盘 LED 状态（bit0 NumLock / bit1 CapsLock / bit2 ScrollLock…） */
volatile uint8_t KB_LED_Cur_Status = 0x00;

/**
 * @brief 低功耗进出操作
 * @note  本固件**不进入低功耗**：这是一个要求低延迟的实时注入设备，
 *        睡眠会引入不可预测的唤醒延迟，且唤醒期间 HID 不工作。
 *        所以这里只喂狗，不做任何休眠动作。
 *        若确实需要省电，应改为"仅在无命令通道活跃超过 N 秒后才允许休眠"。
 */
void MCU_Sleep_Wakeup_Operate(void)
{
    /* 保持清醒：见本函数注释。 */
}

/* ============================ 速率映射 ============================ */

uint16_t dev_hid_interval_of(uint8_t rate)
{
    switch (rate)
    {
    case RATE_8K: return HID_INTERVAL_8K;   /* 125us */
    case RATE_4K: return HID_INTERVAL_4K;   /* 250us */
    case RATE_2K: return HID_INTERVAL_2K;   /* 500us */
    case RATE_1K:
    default:      return HID_INTERVAL_1K;   /* 1ms   */
    }
}

uint32_t dev_hid_get_rate_hz(void)
{
    switch (s_rate)
    {
    case RATE_8K: return 8000u;
    case RATE_4K: return 4000u;
    case RATE_2K: return 2000u;
    case RATE_1K:
    default:      return 1000u;
    }
}

/* ============================ 节拍定时器（TIM5） ============================ */

/**
 * 节拍来源：TIM5，基准 1MHz（1us/tick），ARR 决定上报周期
 *   8K → ARR = 125-1
 *   4K → ARR = 250-1
 *   2K → ARR = 500-1
 *   1K → ARR = 1000-1
 * 分频 PSC = (定时器时钟 / 1MHz) - 1，由 RCC_GetClocksFreq 取实时值，
 * 不写死数值（换时钟配置时不会静默跑偏）。
 */
/** 把 TIM5 设成"每 interval 个 125us 输出一次"（interval = bInterval） */
static void tim_set_interval(uint8_t interval)
{
    RCC_ClocksTypeDef clk;
    TIM_TimeBaseInitTypeDef tb;
    uint32_t timer_clk;
    uint32_t per_us;      /* 一个 bInterval 的微秒数 */
    hid_timer_plan_t plan;

    if (interval == 0u) { interval = 1u; }

    per_us=hid_interval_us((s_mode==MODE_PASSTHROUGH && s_clone_on) ? s_source_speed : 2u,interval);
    if (!per_us) { return; }

    RCC_PB1PeriphClockCmd(RCC_PB1Periph_TIM5, ENABLE);
    RCC_GetClocksFreq(&clk);
    timer_clk = clk.PCLK1_Frequency;
    if ((RCC->CFGR0 & RCC_PPRE1) != RCC_PPRE1_DIV1) { timer_clk *= 2u; }

    if (!hid_timer_plan(timer_clk,per_us,&plan)) { return; }

    memset(&tb, 0, sizeof(tb));
    tb.TIM_Prescaler = plan.prescaler;
    tb.TIM_Period = plan.reload;
    tb.TIM_ClockDivision = TIM_CKD_DIV1;
    tb.TIM_CounterMode   = TIM_CounterMode_Up;
    TIM_TimeBaseInit(TIM5, &tb);

    TIM_ClearITPendingBit(TIM5, TIM_IT_Update);
    TIM_ITConfig(TIM5, TIM_IT_Update, ENABLE);
    NVIC_SetPriority(TIM5_IRQn, 2u);
    NVIC_EnableIRQ(TIM5_IRQn);
    TIM_Cmd(TIM5, ENABLE);
}

/**
 * @brief 按**当前生效的间隔**重设输出节拍
 *
 * 性能模式 = 我们自己的档位；透传模式 = 真设备声明的间隔（见 s_eff_interval）。
 * 只在主循环里调用（会重配 TIM5）。
 */
void dev_hid_update_rate(void)
{
    if(s_mode==MODE_GAMEPAD){s_eff_interval=HID_INTERVAL_1K;tim_set_interval(HID_INTERVAL_1K);return;}
    tim_set_interval(s_eff_interval);
    link_log("hid cadence %u (mode=%u, %s)", (unsigned)s_eff_interval, (unsigned)s_mode,
             (s_mode == MODE_PASSTHROUGH) ? "passthrough" : "perf");
}

static void tim_rate_init(uint8_t rate)
{
    RCC_ClocksTypeDef clk;
    TIM_TimeBaseInitTypeDef tb;
    uint32_t timer_clk;
    uint16_t arr;

    RCC_PB1PeriphClockCmd(RCC_PB1Periph_TIM5, ENABLE);
    RCC_GetClocksFreq(&clk);
    timer_clk = clk.PCLK1_Frequency;
    /* APB1 分频不为 1 时定时器时钟是 APB1 的 2 倍 */
    if ((RCC->CFGR0 & RCC_PPRE1) != RCC_PPRE1_DIV1)
    {
        timer_clk *= 2u;
    }

    switch (rate)
    {
    case RATE_8K: arr = 125u  - 1u; break;
    case RATE_4K: arr = 250u  - 1u; break;
    case RATE_2K: arr = 500u  - 1u; break;
    case RATE_1K:
    default:      arr = 1000u - 1u; break;
    }

    memset(&tb, 0, sizeof(tb));
    tb.TIM_Prescaler     = (uint16_t)(timer_clk / 1000000u - 1u);
    tb.TIM_Period        = arr;
    tb.TIM_ClockDivision = TIM_CKD_DIV1;
    tb.TIM_CounterMode   = TIM_CounterMode_Up;
    TIM_TimeBaseInit(TIM5, &tb);

    TIM_ClearITPendingBit(TIM5, TIM_IT_Update);
    TIM_ITConfig(TIM5, TIM_IT_Update, ENABLE);

    /* 优先级数值（小 = 高）。★ 但请看清这套芯片的实际语义：
     *   CH32V4x7 默认 **没有抢占优先级**（CSR 0x804 bit[3:2] = 0，工程从未改过），
     *   所以 1/2/12/15 这些值只决定"同时挂起时谁先跑"，**不构成抢占层次** ——
     *   ISR 之间不会互相打断。
     *   真正要守的纪律因此是：**中断里不许做重活**（见 dispatch.h 的说明），
     *   而不是"靠优先级把重活压住"。 */
    NVIC_SetPriority(TIM5_IRQn, 2u);
    NVIC_EnableIRQ(TIM5_IRQn);

    TIM_Cmd(TIM5, ENABLE);

    link_log("hid rate %uHz interval %u",
             (unsigned)dev_hid_get_rate_hz(), (unsigned)s_interval);
}

/* ============================ 输出 ============================ */

/**
 * @brief 把一个报文写进指定端点（非阻塞，端点忙则放弃本周期）
 * @return 1 = 已提交，0 = 端点忙（调用方负责下周期重试或被 state 的
 *          队列机制自然吸收）
 */
static int ep_send(uint8_t ep, const uint8_t *data, uint16_t len)
{
    if(ep<1u || ep>7u || len>512u) { return 0; }
    volatile uint8_t txctrl = USBHSD_UEP_TXCTRL(ep);

    if ((txctrl & USBHS_UEP_T_RES_MASK) != USBHS_UEP_T_RES_NAK)
    {
        return 0;   /* 上一包还没走，本周期跳过 */
    }

    memcpy(USBHSD_UEP_TXBUF(ep), data, len);
    USBHSD_UEP_TLEN(ep) = len;
    USBHSD_UEP_TXCTRL(ep) =
        (uint8_t)((txctrl & (uint8_t)~USBHS_UEP_T_RES_MASK) | USBHS_UEP_T_RES_ACK);
    return 1;
}

static int output_ready(void *context, uint8_t ep)
{
    (void)context;
    return (USBHSD_UEP_TXCTRL(ep) & USBHS_UEP_T_RES_MASK) == USBHS_UEP_T_RES_NAK;
}

static int output_send(void *context, uint8_t ep, const uint8_t *data, uint16_t len)
{
    (void)context;
    return ep_send(ep, data, len);
}

/** Timer output and the guarded, eligible early command path share this code. */
static hid_output_result_t dev_hid_emit(void)
{
    static const hid_output_io_t io = { NULL, output_ready, output_send };
    hid_output_result_t result={0};
    if (!s_enum || s_reconfigure_pending) { return result; }
    if(s_mode==MODE_GAMEPAD){
        state_out_t state;gp_input_t input,physical;gp_mapper_t mapper;uint8_t report[GP_REPORT_BYTES],real_gamepad[GP_REPORT_BYTES];
        if(!output_ready(NULL,1))return result;
        memset(&physical,0,sizeof(physical));physical.mouse=state_real_button_report();physical.modifiers=state_real_kbd_mod();memcpy(physical.keys,state_real_kbd_keys(),6);
        physical.wheel=g_real.acc_wheel>0?1:g_real.acc_wheel<0?-1:0;
        if(s_gp_config[GP_REAL_INPUT_POLICY]==1)state_take_injected_output(&state,state_now_ms());else state_take_output(&state,state_now_ms());
        memset(&input,0,sizeof(input));input.dx=state.dx;input.dy=state.dy;input.wheel=state.wheel;
        input.mouse=state.btn_mask;input.modifiers=state.kbd_mod;memcpy(input.keys,state.kbd_keys,6);
        input.switch_from_physical=1;input.switch_down=gp_switch_mask(s_gp_config,&physical);input.force_down=gp_force_layout_mask(s_gp_config,&physical);
        state_real_gamepad(real_gamepad);input.real_gamepad=real_gamepad;
        mapper=s_gp_mapper;gp_map(&mapper,s_gp_config,&input,state_now_ms(),report);
        if(output_send(NULL,1,report,sizeof(report)))s_gp_mapper=mapper;else state_restore_mouse_output(&state);
        return result;
    }
    extern volatile uint8_t USBHS_HidProtocol[2];
    result = (s_clone_on && !s_clone_busy && clone_stream_active()) ? clone_stream_tick(&io)
        : hid_output_tick(&s_output, &io, USBHS_HidProtocol[1]==0);
    if (result.mouse_sent) { safety_stat_inc_hid_tick(); }
    if (result.real_move) { safety_stat_inc_real_sent(1u); }
    if (result.injected_move) { safety_stat_inc_inj_sent(1u); }
    if (result.keyboard_sent) { safety_stat_inc_kbd_sent(1u); }
    if (result.buttons_changed) { dispatch_async_buttons(); }
    return result;
}

void dev_hid_kick_output(void)
{
    uint32_t irq,started;hid_output_result_t result;
    if(!s_enum || s_reconfigure_pending || s_clone_busy || s_mode==MODE_GAMEPAD)return;
    started=runtime_perf_now();irq=crit_enter();
    if(!hid_output_fast_allowed(s_mode)){crit_exit(irq);return;}
    /* Share state and endpoint ownership with TIM5; never overwrite an ACKed
     * report. At most one mouse, one auxiliary and one keyboard submission. */
    result=dev_hid_emit();crit_exit(irq);
    runtime_perf_fast(runtime_perf_now()-started,(uint8_t)(result.mouse_sent||result.keyboard_sent));
}

/* ============================ 设备身份克隆 ============================ */


uint8_t dev_hid_build_clone(void)
{
    if(s_mode==MODE_GAMEPAD){dev_hid_clear_clone();return 0;}
    const uint8_t *d;
    uint16_t       n;
    uint16_t       rlen;
    clone_emit_plan_t plan;

    /* ★★ 发布顺序（本函数所有状态改动的顺序都不能随便调）：
     *   1) 先把"生效"标志全部清掉 —— 之后 USB 中断里的 getter 一律回退自带；
     *   2) 再慢慢改写 s_clone（这期间谁都看不到它）；
     *   3) 最后按"数据在前、标志在后"的顺序发布，并用编译器屏障隔开，
     *      保证中断一旦看到 s_clone_on==1，它读到的 map/标志已经全部就位。 */
    clone_stream_clear();
    clone_out_reset();
    clone_control_abort();
    s_clone_busy        = 1u;
    s_clone_on          = 0u;
    s_clone_map_valid   = 0u;
    s_clone_kbd_uses_rid = 0u;
    s_clone_kbd_rid     = 0u;
    s_source_device=host_hid_source_device();
    s_source_generation=host_hid_source_generation();
    s_source_speed=host_hid_source_speed();s_source_attempt=s_source_generation;
    clone_fallback(&s_clone);
    s_clone.source_speed=s_source_speed;

    /* 1) 设备描述符（必备） */
    d = host_hid_get_device_desc(&n);
    if (d == NULL || clone_set_device_desc(&s_clone, d, n) == 0u) { goto fail; }

    {
        const clone_source_t *source=clone_source_selected(NULL);
        if(source){s_clone.strings=source->data.strings;
                   s_clone.report_roles_captured=source->data.report_roles_captured;s_clone.mouse_iface=source->data.mouse_iface;s_clone.mouse_iface_known=source->data.mouse_iface_known;
                   s_clone.kbd_iface=source->data.kbd_iface;s_clone.kbd_iface_known=source->data.kbd_iface_known;}
    }
    /* 2) 配置描述符（必备）—— 没有它就谈不上克隆结构 */
    d = host_hid_get_config_desc(&n);
    if (d == NULL || clone_set_config_desc(&s_clone, d, n) == 0u) { goto fail; }

    /* 3) 报表描述符（可选，但缺了会导致被控机用错格式解释报表） */
    d = host_hid_get_report_desc(1u /* 鼠标 */, &rlen);
    if (d != NULL && rlen != 0u)
    {
        (void)clone_set_report_desc(&s_clone, 1u, d, rlen);
    }
    d = host_hid_get_report_desc(2u /* 键盘 */, &rlen);
    if (d != NULL && rlen != 0u)
    {
        (void)clone_set_report_desc(&s_clone, 2u, d, rlen);
    }

    /* 3.4) ★ 辅助（厂商）接口的报表描述符：原样留存、原样转发。
     *      厂商的配置软件会打开厂商接口并先读走它的报表描述符；
     *      没有这份东西，那个接口在 Windows 里就装不上，软件会说"认不出设备"。 */
    {
        uint8_t n = host_hid_aux_report_count();
        uint8_t i;
        for (i = 0u; i < n; i++)
        {
            uint8_t        aif = 0u;
            uint16_t       alen = 0u;
            const uint8_t *ad = host_hid_get_aux_report(i, &aif, &alen);
            if (ad != NULL)
            {
                (void)clone_set_aux_report_desc(&s_clone, aif, ad, alen);
            }
        }
    }

    /* 3.45) ★ MS OS 描述符（0xEE 串 + 扩展兼容 ID）：
     *       很多游戏外设的配置软件是通过 WinUSB 打开设备的，靠的就是这两样。
     *       我们抓真设备的原样转发 —— 不猜、不编。 */
    {
        uint16_t       olen = 0u;
        const uint8_t *od = host_hid_get_os_string(&olen);
        if (od != NULL) { (void)clone_set_os_string(&s_clone, od, olen); }

        od = host_hid_get_os_compat(&olen);
        if (od != NULL) { (void)clone_set_os_compat(&s_clone, od, olen); }
    }

    /* 3.9) ★ 按工作模式设定"保真档位"：
     *   透传模式 → 端点保真、间隔不碰（传 0）、序列号保持真设备的（传 0）
     *   性能模式 → 端点重排到我们自己的 EP1/EP2、间隔改成我们的上报率、
     *              序列号换成我们自己的索引（两块板子插同一台机器不撞号） */
    s_clone.keep_ep = (uint8_t)((s_mode == MODE_PASSTHROUGH) ? 1u : 0u);
    s_serial_index=clone_serial_index(&s_clone);

    /* 4) 消毒：改端点地址/包长/间隔，判能力是否够 */
    if (clone_finalize(&s_clone,
                       (uint8_t)((s_mode == MODE_PASSTHROUGH) ? 0u : s_interval),
                       (uint8_t)((s_mode == MODE_PASSTHROUGH) ? 0u : s_serial_index)) == 0u)
    {
        goto fail;
    }

    /* 4.4) ★★ 模板里没有键盘接口 → 补一个**我们自己的**键盘接口。
     *
     *   为什么必须补：克隆是"把真设备那份配置原样转发"，所以模板（优先鼠标）里
     *   没有键盘接口时，被控机拿到的描述符里就没有键盘接口 —— 它**永远不会去轮询 EP1**。
     *   而 dev_hid_emit() 仍然把键盘报表往 EP1 发 → **真键盘透传与键盘注入双双失声**。
     *   补上之后就是"你的鼠标身份 + 一个键盘接口"，键鼠都能用。
     *
     *   补不了（描述符没空间 / EP1 已被占用）不算致命：鼠标照常工作，
     *   键盘仍然不可用，但会**明确记日志**，不会静默。 */
    if (s_clone.has_kbd == 0u && s_mode == MODE_PASSTHROUGH)
    {
        /* ★ 透传模式**不补**：补一个键盘接口就等于改了描述符，不再"和真设备一样"。
         *   代价如实告诉用户：模板（鼠标）不带键盘接口时，键盘既透传不出去、
         *   也注入不出去 —— 要用键盘就得用性能模式。 */
        link_log("mode=passthrough: 模板无可合并键盘接口 → 不补（保持忠实）；"
                 "此模式下键盘不可用，需要键盘请用性能模式");
    }
    else if (s_clone.has_kbd == 0u)
    {
        if (clone_add_keyboard_iface(&s_clone, CLONE_EP_KBD_IN,
                                     Desc_Report_Keyboard_Len, (uint8_t)s_interval) != 0u)
        {
            link_log("clone: 模板无可合并键盘接口 → 已补 iface=%u ep=0x%02X",
                     (unsigned)s_clone.kbd_iface_injected,
                     (unsigned)(CLONE_EP_KBD_IN | 0x80u));
        }
        else
        {
            link_log("clone: 警告 —— 模板无键盘接口且补不进去（空间/端点冲突），"
                     "键盘将不可用（鼠标不受影响）");
        }
    }

    /* 4.5) ★★ 自洽性校验（2026-10-15 二轮审计补）：
     *      被控机是按**我们转发出去的那份描述符**来解释我们发的报表的，
     *      所以"我们发得出来"必须覆盖"描述符说的格式"，否则就是描述符与数据
     *      打架 —— 现象是**鼠标乱飘 / 键盘幽灵按键**，而且不会有任何报错。
     *      判定逻辑在 hid_clone.c（那里能被主机侧单元测试覆盖）。 */
    if (clone_plan_emit(&s_clone, &plan) == 0u)
    {
        s_clone.err = CLONE_ERR_BAD_STRUCT;
        link_log("clone REJECTED: 我们发不出符合这份描述符的报表"
                 "(mouse_len=%u kbd_len=%u) -> 回退自带身份",
                 (unsigned)s_clone.rpt_mouse_len, (unsigned)s_clone.rpt_kbd_len);
        goto fail;
    }
    if((s_clone.has_mouse && (!plan.map_valid || !plan.mouse_map.x.is_relative || !plan.mouse_map.y.is_relative ||
                            hid_mouse_report_len(&plan.mouse_map)>255u)) ||
       (s_clone.has_kbd && !s_clone.kbd_iface_injected && !s_clone.rpt_kbd_len)){
        s_clone.err=CLONE_ERR_UNSUPPORTED;goto fail;
    }
    {
        uint8_t i;
        for(i=0;i<s_clone.ep_count;i++)if(s_clone.ep[i].is_in){
            uint16_t needed=s_clone.ep[i].usage==CLONE_USAGE_MOUSE?hid_mouse_report_len(&plan.mouse_map):
                s_clone.ep[i].usage==CLONE_USAGE_KBD?(uint16_t)plan.kbd_report_bytes:0;
            if(needed>s_clone.ep[i].mps){s_clone.err=CLONE_ERR_BAD_STRUCT;goto fail;}
        }
    }
    s_clone_map          = plan.mouse_map;
    s_clone_map_valid    = plan.map_valid;
    s_clone_kbd_uses_rid = plan.kbd_uses_rid;
    s_clone_kbd_rid      = plan.kbd_rid;

    /* ★ 端点配置快照（中断里要用）
     *
     * ★★ 必须在**一个临界区**里"复制 + 放计数"（2026-10-15 三轮审计）。
     *   消费者是 USB 设备中断（总线复位时厂商栈调 dev_hid_arm_endpoints()），
     *   而主循环这里原来是**原地逐条覆盖** s_arm[]，最后才更新 s_arm_count：
     *   覆盖过程中如果发生总线复位，中断会读到"**计数是旧的、条目是半新的**"，
     *   于是把端点配成地址/MPS 混合的错误组合 —— 被控机枚举时看到的端点
     *   与描述符对不上（表现为厂商接口超时、驱动认不出设备）。
     *   复制量 ≤ 8 条 × 6 字节，几百个周期，掩中断完全可接受。 */
    {
        clone_arm_t tmp[8];
        uint8_t     n = clone_build_arm_list(&s_clone, tmp, 8u);
        uint32_t    cs = crit_enter();

        memcpy(s_arm, tmp, (size_t)n * sizeof(tmp[0]));
        s_arm_count = n;

        crit_exit(cs);
    }

    /* 数据都写完了，再放"生效"标志（编译器屏障：不许把这些写重排到标志之后） */
    __asm__ volatile ("" ::: "memory");
    /* ★ 节奏：透传模式跟着真设备走（真鼠标 1ms → 我们就 1ms 发一次），
     *   性能模式用我们自己的档位（8K）。
     * ★★ 顺序要紧：端点号与节奏都属于"中断会读的数据"，必须**先写数据、后放标志**
     *   （下面才 s_clone_on = 1）。原来端点号写在标志之后，那一瞬间中断会用
     *   "新的报表格式 + 旧的端点号"发一包 —— 被控机按旧描述符解释新格式。 */
    if (s_mode == MODE_PASSTHROUGH)
    {
        const uint8_t real_iv = clone_primary_interval(&s_clone);
        s_eff_interval = (real_iv != 0u) ? real_iv : (uint8_t)dev_hid_interval_of(s_rate);
        link_log("mode=passthrough: 输出节奏跟随真设备 interval=%u", (unsigned)s_eff_interval);
    }
    else
    {
        s_eff_interval = (uint8_t)dev_hid_interval_of(s_rate);
    }
    {
        const uint8_t mep = clone_ep_for_usage(&s_clone, CLONE_USAGE_MOUSE);
        const uint8_t kep = clone_ep_for_usage(&s_clone, CLONE_USAGE_KBD);
        s_mouse_ep = (mep != 0u) ? mep : (uint8_t)CLONE_EP_MOUSE_IN;
        s_kbd_ep   = (kep != 0u) ? kep : (uint8_t)CLONE_EP_KBD_IN;
    }

    clone_stream_configure(host_hid_source_device(),host_hid_source_generation(),&s_clone,&s_clone_map);
    clone_out_configure(s_source_device,&s_clone);
    s_clone_on    = 1u;
    s_clone_busy  = 0u;

    /* ★ 节奏落地：TIM5 按生效间隔重设。**在这里做**（而不是只靠调用方），
     *   否则"用身份命令建克隆"这条路径不会改节奏 —— 切模型后注入延迟会**静默**退化。 */
    dev_hid_update_rate();

    if(s_mode==MODE_PERF)s_clone.str_missing_mask&=(uint8_t)~4u;
    if (s_clone.str_missing_mask != 0u)
    {
        /* 记一笔：说明真设备有字符串我们没取到，克隆不完整但不致命 */
        link_log("clone: 字符串索引缺失 mask=%02X（回退空串）",
                 (unsigned)s_clone.str_missing_mask);
    }
    link_log("clone OK: %04X:%04X mouse_ep=%u kbd_ep=%u",
             (unsigned)s_clone.vid, (unsigned)s_clone.pid,
             (unsigned)clone_ep_for_usage(&s_clone, 1u),
             (unsigned)clone_ep_for_usage(&s_clone, 2u));

    /* ★ 软重连由**调用方**做（见 dispatch.c 的延迟重活）：
     *   这里做的话，调用方"建克隆 + 重连"会重连两次（每次约 20ms 忙等）。
     *   契约：返回 1 之后描述符已经换好，重新枚举即可生效。 */
    return 1u;

fail:
    s_clone_failure=s_clone.err?s_clone.err:CLONE_ERR_NO_DATA_EP;
    s_eff_interval = (uint8_t)dev_hid_interval_of(s_rate);   /* 克隆没了 → 用自己的节奏 */
    s_mouse_ep = CLONE_EP_MOUSE_IN;                          /* 端点回到自带布局 */
    s_kbd_ep   = CLONE_EP_KBD_IN;
    dev_hid_update_rate();
    /* ★ fail-safe：克隆失败绝不能让设备枚举不出来。
     *   回到自带描述符，用户至少还能用。 */
    s_clone_on = 0u;
    s_clone_map_valid = 0u;          /* 描述符回退了，报表也必须回到自带格式 */
    s_clone_kbd_uses_rid = 0u;
    clone_fallback(&s_clone);
    s_clone.err=s_clone_failure;
    {
        const uint32_t cs = crit_enter();
        s_arm_count = 0u;       /* 与发布/快照同一把锁：中断此刻要么看到整份旧清单，要么看到"没有" */
        crit_exit(cs);
    }
    s_clone_busy = 0u;
    link_log("clone REJECTED (%s) -> 使用自带描述符",
             clone_err_name(s_clone.err));
    return 0u;
}

uint8_t dev_hid_clone_active(void) { return (s_clone_on && !s_clone_busy) ? 1u : 0u; }

const char *dev_hid_clone_reason(void)
{
    return dev_hid_clone_active()?"ok":s_clone.err?clone_err_name(s_clone.err):"local identity";
}

const uint8_t *dev_hid_dev_desc(void)
{
    if(s_mode==MODE_GAMEPAD)return s_gp_device;
    /* ★ 重建中一律回退自带：本函数在 USB 设备中断里被调用，看到的东西必须自洽 */
    return (s_clone_on && !s_clone_busy) ? s_clone.dev_desc : Desc_Device;
}

const uint8_t *dev_hid_cfg_desc(uint16_t *len)
{
    if(s_mode==MODE_GAMEPAD){if(len)*len=sizeof(s_gp_descriptor);return s_gp_descriptor;}
    if (s_clone_on && !s_clone_busy)
    {
        if (len) { *len = s_clone.cfg_len; }
        return s_clone.cfg_desc;
    }
    if (len) { *len = Desc_Config_Len; }
    return Desc_Config;
}

const uint8_t *dev_hid_hid_desc_for_iface(uint8_t iface_num, uint16_t *len)
{
    const uint8_t *cfg;
    uint16_t       cfg_len = 0u;

    cfg = dev_hid_cfg_desc(&cfg_len);
    if (cfg == NULL) { if (len) { *len = 0u; } return NULL; }

    /* ★ 官方设备栈给的是**接口号**（wIndex），所以必须按接口号查。
     *   以前这里按"协议"猜（0 = 键盘、1 = 鼠标），只对我们自带的布局成立；
     *   克隆之后接口编号来自真设备（鼠标可能是接口 1、键盘是 2、还夹着厂商接口），
     *   按协议猜就会把键盘的 HID 描述符答给鼠标那个接口。 */
    return usb_desc_hid_desc_for_iface(cfg, cfg_len, iface_num, len);
}

uint8_t dev_hid_iface_is_mouse(uint8_t iface_num)
{
    const uint8_t *cfg;
    uint16_t       cfg_len = 0u;

    cfg = dev_hid_cfg_desc(&cfg_len);
    if (cfg == NULL) { return 0u; }
    return (uint8_t)((usb_desc_iface_protocol(cfg, cfg_len, iface_num) == 0x02u) ? 1u : 0u);
}

uint8_t dev_hid_iface_is_keyboard(uint8_t iface_num)
{
    const uint8_t *cfg;
    uint16_t       cfg_len = 0u;

    cfg = dev_hid_cfg_desc(&cfg_len);
    if (cfg == NULL) { return 0u; }
    return (uint8_t)((usb_desc_iface_protocol(cfg, cfg_len, iface_num) == 0x01u) ? 1u : 0u);
}

/**
 * @brief MS OS 的 0xEE 字符串（WinUSB 绑定用）—— 没有克隆/没抓到则 NULL
 *
 * ★ 在 EP0 中断里被调用，所以只读已发布的状态（重建中一律回 NULL）。
 */
const uint8_t *dev_hid_os_string_desc(uint16_t *len)
{
    if(s_mode==MODE_GAMEPAD)return dev_hid_string_desc(0xEE,len);
    if (s_clone_on && !s_clone_busy && s_clone.os_str_present != 0u)
    {
        if (len) { *len = s_clone.os_str_len; }
        return s_clone.os_str;
    }
    if (len) { *len = 0u; }
    return NULL;
}

/**
 * @brief MS OS "扩展兼容 ID" 描述符（WinUSB 绑定用）
 * @param req_code 主机发来的 bRequest（必须等于真设备的厂商请求码）
 * @param index    主机发来的 wIndex（扩展兼容 ID 固定是 4）
 * @return 抓到的那份原样数据；对不上/没有则 NULL（调用方回 STALL）
 *
 * ★ 校验请求码是必须的：0xEE 串里写着厂家自己的请求码，主机必须用它；
 *   别的值我们就该 STALL，而不是把兼容 ID 交出去。
 */
const uint8_t *dev_hid_os_compat_desc(uint8_t req_code, uint16_t index, uint16_t *len)
{
    if (s_clone_on && !s_clone_busy &&
        s_clone.os_compat_present != 0u &&
        s_clone.os_vendor_code != 0u &&
        req_code == s_clone.os_vendor_code &&
        index == 4u)
    {
        if (len) { *len = s_clone.os_compat_len; }
        return s_clone.os_compat;
    }
    if (len) { *len = 0u; }
    return NULL;
}

/**
 * @brief 按**接口号**取该接口要用的报表描述符（键盘/鼠标），辅助接口返回 NULL
 *
 * 与 dev_hid_hid_desc_for_iface() 同一个理由：官方设备栈只给接口号。
 * 若那个接口不是键盘也不是鼠标（厂商接口 / HID 协议 0），我们**没有**它的
 * 报表描述符 —— 返回 NULL 让上层回 STALL，而不是拿鼠标的报表去冒充。
 */
const uint8_t *dev_hid_report_desc_for_iface(uint8_t iface_num, uint16_t *len)
{
    if(dev_hid_clone_active()){
        if(s_clone.mouse_iface_known && iface_num==s_clone.mouse_iface)return dev_hid_report_desc(1u,len);
        if(s_clone.kbd_iface_known && iface_num==s_clone.kbd_iface)return dev_hid_report_desc(2u,len);
        if(s_clone.kbd_iface_injected && iface_num==s_clone.kbd_iface_injected)return dev_hid_report_desc(2u,len);
        return clone_get_aux_report_desc(&s_clone,iface_num,len);
    }
    if (dev_hid_iface_is_keyboard(iface_num)) { return dev_hid_report_desc(2u, len); }
    if (dev_hid_iface_is_mouse(iface_num))    { return dev_hid_report_desc(1u, len); }

    /* ★ 辅助（厂商）接口：把真设备那份**原样**给他。
     *   我们不为它合成数据，但"把它自己的报表描述符原样回过去"是厂商软件能
     *   认出设备的前提（Windows 要先给这个接口装上 HID 才谈得上打开它）。
     *   没有存到（超长/超过槽位）→ 如实回 NULL（STALL），**绝不截断**。 */
    if (s_clone_on && !s_clone_busy)
    {
        return clone_get_aux_report_desc(&s_clone, iface_num, len);
    }

    if (len) { *len = 0u; }
    return NULL;
}

const uint8_t *dev_hid_report_desc(uint8_t kind, uint16_t *len)
{
    if (s_clone_on && !s_clone_busy)
    {
        if (kind == 2u && s_clone.rpt_kbd_len != 0u)
        {
            if (len) { *len = s_clone.rpt_kbd_len; }
            return s_clone.rpt_kbd;
        }
        if (kind == 1u && s_clone.rpt_mouse_len != 0u)
        {
            if (len) { *len = s_clone.rpt_mouse_len; }
            return s_clone.rpt_mouse;
        }
        /* Only an explicitly added keyboard uses the built-in report. */
        if(kind!=2u || !s_clone.kbd_iface_injected){if(len)*len=0;return NULL;}
    }
    if (kind == 2u)
    {
        if (len) { *len = Desc_Report_Keyboard_Len; }
        return Desc_Report_Keyboard;
    }
    if (len) { *len = Desc_Report_Mouse_Len; }
    return Desc_Report_Mouse;
}

/* 第 3 顺位的兜底：合法的空字符串描述符（bLength=2, STRING, 0 个字符）。
 * ★ 缺字符串绝不能让枚举失败，所以宁可给空串也不 STALL。 */
static const uint8_t s_str_empty[2] = { 0x02, 0x03 };

const uint8_t *dev_hid_string_desc(uint8_t index, uint16_t *len)
{
    if(s_mode==MODE_GAMEPAD){
        static uint8_t text[254];const gp_profile_t *p=gp_profile(gp_model_id(s_gp_config));const char *s;unsigned n=0;
        if(index==0xEE){static const uint8_t os[]={18,3,'M',0,'S',0,'F',0,'T',0,'1',0,'0',0,'0',0,0x20,0};if(len)*len=18;return os;}
        if(index==1 || index==2){s=index==1?"Janus compatibility profile":p->model;
            while(s[n] && n<126u){text[2+n*2]=(uint8_t)s[n];text[3+n*2]=0;n++;}
            text[0]=(uint8_t)(2+n*2);text[1]=3;if(len)*len=text[0];return text;
        }
        return usb_desc_get_string(index,len);
    }

    /* ★ MS OS 的 0xEE：我们的索引表只到 7，单独一条路（见 dev_hid_os_string_desc） */
    if (index == 0xEEu) { return dev_hid_os_string_desc(len); }

    const uint8_t *p;
    uint16_t       n = 0u;

    if(s_clone_on && s_mode==MODE_PERF && index==s_serial_index){return usb_desc_get_string(3u,len);}
    /* 1) 克隆里的真设备字符串 */
    if (s_clone_on && !s_clone_busy)
    {
        p = clone_get_string(&s_clone, index, &n);
        if (p != NULL && n != 0u)
        {
            if (len) { *len = n; }
            return p;
        }
    }

    if(s_clone_on && !s_clone_busy && !(s_mode==MODE_PERF && index==s_serial_index)){
        if(len)*len=sizeof(s_str_empty);return s_str_empty;
    }
    /* 2) 自带的 */
    p = usb_desc_get_string(index, &n);
    if (p != NULL && n != 0u)
    {
        if (len) { *len = n; }
        return p;
    }

    /* 3) 空串兜底 */
    if (len) { *len = sizeof(s_str_empty); }
    return s_str_empty;
}

/* ============================ 中断 ============================ */

void TIM5_IRQHandler(void) __attribute__((interrupt("WCH-Interrupt-fast")));
void TIM5_IRQHandler(void)
{
    if (TIM_GetITStatus(TIM5, TIM_IT_Update) != RESET)
    {
        TIM_ClearITPendingBit(TIM5, TIM_IT_Update);

        /* ★ 直接在这里输出：8K 下主循环不可能保证 125us 的确定性 */
        dev_hid_emit();
    }
}

/* ============================ 对外接口 ============================ */

void dev_hid_init(void)
{
    gp_defaults(s_gp_config);gp_descriptors(0,s_gp_device,s_gp_descriptor);
    usb_desc_sync_report_lengths();
    usb_desc_build_serial();

    usb_desc_set_vidpid(DEF_USB_VID, DEF_USB_PID);
    s_interval = dev_hid_interval_of(s_rate);
    usb_desc_set_interval((uint8_t)s_interval);

    /* 用 USBHS1 控制器（对应板上的 USB1 设备口 / PA11-PA12） */
    USBHS_Device_Init(DISABLE);
    USBHS_Device_Init(ENABLE);

    /* 厂商栈刚把 EP0/EP1/EP2 配好；克隆里的厂商接口端点要我们自己补上
     * （此时还没有克隆 → 本调用是空操作，等克隆建好会在下面再 arm 一次） */
    dev_hid_arm_endpoints();

    s_enum = 0u;
    s_last_btn = 0u;
    hid_output_init(&s_output);
    s_kbd_retry = 0u;
    clone_fallback(&s_clone);
    s_clone_on = 0u;
    s_clone_map_valid = 0u;
    s_clone_kbd_uses_rid = 0u;
    s_clone_kbd_rid = 0u;
    {
        const uint32_t cs = crit_enter();
        s_arm_count = 0u;
        crit_exit(cs);
    }
    s_mouse_ep = CLONE_EP_MOUSE_IN;
    s_kbd_ep   = CLONE_EP_KBD_IN;

    tim_rate_init(s_rate);

    link_log("dev_hid init vid=%04X pid=%04X",
             (unsigned)DEF_USB_VID, (unsigned)DEF_USB_PID);
}

/* ============================ 端点配置（B-1） ============================ */

/**
 * @brief 按"生效的克隆"把用到的端点真的配置起来
 *
 * 背景：厂商设备栈只配 EP0/EP1/EP2（`USBHS_Device_Endp_Init`）。
 * 克隆出来的描述符里还可能有**厂商接口的端点**（EP3..EP7）——它们"写在描述符里、
 * 硬件里却没使能"。被控机一旦去访问那些端点，得到的是**没有任何响应**（不是 NAK）：
 * 驱动那边表现为**超时**，于是"认不出设备"。
 *
 * 本函数做的就是把这些端点按描述符**如实配起来**：
 *   · 使能 TX/RX、写 wMaxPacketSize、写类型（中断/批量）；
 *   · 我们**不发数据**的端点（辅助）把 TX/RX 置成 **NAK** ——
 *     这是"设备在、但此刻没数据"的标准回答，主机只会稍后再来，不会当成坏设备。
 *
 * ★ 安全边界（很重要）：
 *   1) 只碰 EP1..EP7，**绝不碰 EP0**（控制端点归厂商栈）；
 *   2) Each endpoint has its own aligned DMA buffer; OUT remains NAK while pending.
 *   3) 本函数**会在中断里被调用**（总线复位后厂商栈重设端点 → 见 vendor 补丁 9），
 *      所以里面只做寄存器读改写，不日志、不 memcpy、不调用任何带循环的东西。
 *   4) 没有克隆（s_arm_count == 0）时**一个寄存器都不碰** —— 自带布局下
 *      EP1/EP2 由厂商栈管，本来就够用。
 */
static void arm_one(uint8_t ep, uint8_t is_in, uint8_t attr, uint16_t mps, uint8_t usage)
{
    /* 初值一律 NAK：
     *   · 辅助端点（我们不发数据）→ NAK 就是"设备在、此刻没数据"，主机稍后再来；
     *   · 鼠标/键盘端点 → 数据由 dev_hid_emit() 在 8K 中断里写入并置 ACK，
     *     空闲时保持 NAK 也正是我们想要的（不给被控机塞空报表）。
     * 不用 usage 分支写两种值，是因为两种情况的初值本来就一样。 */
    const uint8_t res    = USBHS_UEP_T_RES_NAK;
    const uint8_t is_iso = (uint8_t)((attr == 1u) ? 1u : 0u);
    (void)usage;

    switch (ep)
    {
    case 1u: USBHSD->UEP1_MAX_LEN = mps;
             if (is_in) { USBHSD->UEP1_TX_CTRL = res; } else { USBHSD->UEP1_RX_CTRL = res; } break;
    case 2u: USBHSD->UEP2_MAX_LEN = mps;
             if (is_in) { USBHSD->UEP2_TX_CTRL = res; } else { USBHSD->UEP2_RX_CTRL = res; } break;
    case 3u: USBHSD->UEP3_MAX_LEN = mps;
             if (is_in) { USBHSD->UEP3_TX_CTRL = res; } else { USBHSD->UEP3_RX_CTRL = res; } break;
    case 4u: USBHSD->UEP4_MAX_LEN = mps;
             if (is_in) { USBHSD->UEP4_TX_CTRL = res; } else { USBHSD->UEP4_RX_CTRL = res; } break;
    case 5u: USBHSD->UEP5_MAX_LEN = mps;
             if (is_in) { USBHSD->UEP5_TX_CTRL = res; } else { USBHSD->UEP5_RX_CTRL = res; } break;
    case 6u: USBHSD->UEP6_MAX_LEN = mps;
             if (is_in) { USBHSD->UEP6_TX_CTRL = res; } else { USBHSD->UEP6_RX_CTRL = res; } break;
    case 7u: USBHSD->UEP7_MAX_LEN = mps;
             if (is_in) { USBHSD->UEP7_TX_CTRL = res; } else { USBHSD->UEP7_RX_CTRL = res; } break;
    default: return;                       /* 0 或非法：什么都不做（EP0 归厂商栈） */
    }

    if (is_in)
    {
        USBHSD_UEP_TXDMA(ep)=(uint32_t)s_ep_in[ep-1u];
        USBHSD->UEP_TX_TOG_AUTO |= USBHSD_UEP_TX_EN(ep);
        USBHSD->UEP_TX_EN |= USBHSD_UEP_TX_EN(ep);
        /* ISO 位要**显式置或清**：上一次克隆用等时端点、这一次不用，
         * 光置不清就会把残留的 ISO 标志留给下一个克隆。 */
        if (is_iso) { USBHSD->UEP_TX_ISO |=  USBHSD_UEP_TX_EN(ep); }
        else        { USBHSD->UEP_TX_ISO &= (uint16_t)~USBHSD_UEP_TX_EN(ep); }
    }
    else
    {
        USBHSD_UEP_RXDMA(ep)=(uint32_t)s_ep_out[ep-1u];
        USBHSD->UEP_RX_TOG_AUTO |= USBHSD_UEP_RX_EN(ep);
        *((volatile uint8_t *)&USBHSD->UEP1_RX_CTRL+(ep-1u)*4u)=clone_out_ready(ep)?USBHS_UEP_R_RES_ACK:USBHS_UEP_R_RES_NAK;
        USBHSD->UEP_RX_EN |= USBHSD_UEP_RX_EN(ep);
        if (is_iso) { USBHSD->UEP_RX_ISO |=  USBHSD_UEP_RX_EN(ep); }
        else        { USBHSD->UEP_RX_ISO &= (uint16_t)~USBHSD_UEP_RX_EN(ep); }
    }
}

/**
 * @brief 关掉克隆、回到自带身份（对齐上位机的"本地身份"）
 *
 * ★★ 为什么必须有：`CMD_SET_IDENTITY(mode=IDENT_LOCAL)` 原来自带分支只发了
 *   一条"已是期望状态"的事件就重连 —— **没有任何代码把 s_clone_on 清掉**，
 *   于是"关闭克隆"根本关不掉：设备描述符仍然来自真设备（伪装还在），
 *   节奏也还停在"跟随真设备"。用户点了关闭、界面显示成功、游戏机那边却毫无变化。
 *
 * 发布顺序同样是"数据在前、标志在后"：先把 map/端点/节奏改回自带布局，再清标志。
 */
void dev_hid_clear_clone(void)
{
    s_source_attempt=0;
    clone_stream_clear();
    clone_out_reset();
    clone_control_abort();
    s_clone_busy = 1u;      /* 重建期间：所有 getter 一律回退自带（见 s_clone_busy 的说明） */
    s_clone_on   = 0u;
    s_clone_map_valid    = 0u;
    s_clone_kbd_uses_rid = 0u;
    s_clone_kbd_rid      = 0u;

    __asm__ volatile ("" ::: "memory");
    s_mouse_ep = CLONE_EP_MOUSE_IN;
    s_kbd_ep   = CLONE_EP_KBD_IN;
    {
        const uint32_t cs = crit_enter();
        s_arm_count = 0u;   /* 端点配置清单也清掉（回到厂商栈那套 EP1/EP2） */
        crit_exit(cs);
    }
    s_eff_interval = (uint8_t)dev_hid_interval_of(s_rate);

    clone_fallback(&s_clone);
    s_clone_busy = 0u;

    dev_hid_update_rate();
    link_log("clone cleared → 使用自带身份");
}

/** 见 arm_one 的说明；本函数在中断上下文里也会被调用 */
void dev_hid_arm_endpoints(void)
{
    if(s_mode==MODE_GAMEPAD){
        /* EP0 must remain enabled for SETUP and descriptor/status transfers.
         * This callback also runs on every bus reset, before enumeration.
         * Clearing bit 0 here prevents Windows reading even the device
         * descriptor and produces Code 43 (descriptor request failed). */
        USBHSD->UEP_TX_EN=USBHS_UEP0_T_EN|USBHSD_UEP_TX_EN(1);
        USBHSD->UEP_RX_EN=USBHS_UEP0_R_EN|USBHSD_UEP_RX_EN(2);
        arm_one(1,1,3,32,0);arm_one(2,0,3,32,0);
        *((volatile uint8_t *)&USBHSD->UEP1_RX_CTRL+4)=USBHS_UEP_R_RES_ACK;return;
    }
    clone_arm_t snap[8];
    uint8_t     i, n;
    uint32_t    cs = crit_enter();

    /* ★ 先把"计数 + 条目"整体快照下来（见发布处的说明）：
     *   计数与条目必须来自**同一份**清单，否则会配出混合组合。
     *   寄存器写放在临界区**外面** —— 那是几十条外设写，不该掩着中断做。 */
    n = s_arm_count;
    if (n > 8u) { n = 8u; }
    if (n != 0u) { memcpy(snap, s_arm, (size_t)n * sizeof(snap[0])); }
    crit_exit(cs);

    if (n == 0u) { return; }               /* 没有克隆 → 不碰任何寄存器 */

    for (i = 0u; i < n; i++)
    {
        arm_one(snap[i].ep, snap[i].is_in, snap[i].attr, snap[i].mps, snap[i].usage);
    }
}

uint8_t dev_hid_get_mode(void) { return s_mode; }

uint8_t dev_hid_get_effective_interval(void) { return s_eff_interval; }

/**
 * @brief 切换工作模式（性能 / 透传）
 *
 * 本函数只改状态；**重建克隆与重连由调用方在主循环里做**
 * （见 dispatch.c 的延迟重活）—— 改描述符 + 软重连连在中断里做是绝对不能的。
 */
void dev_hid_set_mode(uint8_t mode)
{
    uint32_t cs=crit_enter();
    s_reconfigure_pending=1;s_enum=0;
    s_mode=mode<=MODE_GAMEPAD?mode:MODE_PERF;
    if(s_mode==MODE_GAMEPAD)gp_descriptors(gp_model_id(s_gp_config),s_gp_device,s_gp_descriptor);
    memset(&s_gp_mapper,0,sizeof(s_gp_mapper));state_inj_panic();
    /* The physical devices did not disconnect. Preserve held button/key
     * snapshots for the host hotkey listener across USB output-mode changes.
     * Pending reconfiguration already suppresses reports to old endpoints. */
    g_real.acc_dx=g_real.acc_dy=0;g_real.acc_wheel=0;
    clone_stream_flush();crit_exit(cs);
}

static uint8_t s_control_owned;
static uint8_t s_control_halt_ep;
static clone_ep0_pacer_t s_ep0_pacer;
uint8_t dev_hid_usb_speed_mode(void)
{
    if(s_mode==MODE_GAMEPAD)return USBHS_UD_SPEED_FULL;
    return (dev_hid_clone_active() && s_mode==MODE_PASSTHROUGH && s_source_speed!=2u)
         ? USBHS_UD_SPEED_FULL : USBHS_UD_SPEED_HIGH;
}
uint8_t dev_hid_ep0_size(void)
{
    uint8_t size=dev_hid_clone_active()?s_clone.dev_desc[7]:64;
    return (size==8 || size==16 || size==32 || size==64)?size:64;
}
void dev_hid_endpoint_in_done(uint8_t ep)
{
    if(ep && ep<=7u)USBHSD_UEP_TXCTRL(ep)=
        (USBHSD_UEP_TXCTRL(ep)&(uint8_t)~(USBHS_UEP_T_DONE|USBHS_UEP_T_RES_MASK))|USBHS_UEP_T_RES_NAK;
}
void dev_hid_control_reset(void)
{
    clone_control_abort();s_control_owned=0;s_control_halt_ep=0;
}
void dev_hid_bus_reset(void)
{
    memset(&s_gp_mapper,0,sizeof(s_gp_mapper));
    s_usb_reset_count++;
    dev_hid_control_reset();clone_stream_flush();clone_out_configure(s_source_device,dev_hid_clone_active()?&s_clone:NULL);
}
void dev_hid_endpoint_out(uint8_t ep)
{
    volatile uint8_t *control;uint16_t length;
    if(!ep || ep>7)return;
    control=(volatile uint8_t *)&USBHSD->UEP1_RX_CTRL+(ep-1u)*4u;
    length=*((volatile uint16_t *)&USBHSD->UEP1_RX_LEN+(ep-1u)*2u);
    *control=(*control&~(USBHS_UEP_R_DONE|USBHS_UEP_R_RES_MASK))|USBHS_UEP_R_RES_NAK;
    if(s_mode==MODE_GAMEPAD){
        if(ep==2 && length==8 && s_ep_out[1][0]==0 && s_ep_out[1][1]==8){s_gp_feedback[0]=s_ep_out[1][3];s_gp_feedback[1]=s_ep_out[1][4];}
        else if(ep==2 && length==3 && s_ep_out[1][0]==1 && s_ep_out[1][1]==3)s_gp_feedback[2]=s_ep_out[1][2];
        *control=(*control&~USBHS_UEP_R_RES_MASK)|USBHS_UEP_R_RES_ACK;return;
    }
    if(dev_hid_clone_active())clone_out_offer(ep,s_ep_out[ep-1],length,state_now_ms());
}
static uint8_t control_descriptor_is_local(const uint8_t setup[8])
{
    uint8_t type=setup[3];
    if(setup[1]!=6u)return 0;
    if(setup[0]==0x80u)return type==1u || type==2u || type==3u;
    return setup[0]==0x81u && (type==0x21u || type==0x22u);
}

static void reset_cloned_endpoint(uint8_t device,uint8_t local,uint8_t real);

static uint8_t cloned_interface(uint8_t iface,uint8_t reset)
{
    uint8_t active=0,found=0;
    for(uint16_t off=0;off+2u<=s_clone.cfg_len;) {
        const uint8_t *d=s_clone.cfg_desc+off;
        if(d[0]<2u || off+d[0]>s_clone.cfg_len)break;
        if(d[1]==4u && d[0]>=9u) {
            active=(uint8_t)(d[2]==iface && d[3]==0u);
            if(active)found=1;
        }
        if(reset && active && d[1]==5u && d[0]>=7u) {
            for(uint8_t i=0;i<s_clone.ep_count;i++) {
                const clone_ep_map_t *ep=&s_clone.ep[i];
                if(d[2]!=(uint8_t)(ep->our_ep|(ep->is_in?0x80u:0u)))continue;
                reset_cloned_endpoint(s_source_device,d[2],ep->real_addr);
                break;
            }
        }
        off=(uint16_t)(off+d[0]);
    }
    return found;
}

static void reset_cloned_endpoint(uint8_t device,uint8_t local,uint8_t real)
{
    const uint8_t ep=(uint8_t)(local&15u);
    const uint16_t bit=(uint16_t)(1u<<ep);
    clone_usb_reset_toggle(device,real);
    if(local&0x80u) {
        const uint16_t automatic=USBHSD->UEP_TX_TOG_AUTO;
        USBHSD->UEP_TX_TOG_AUTO=(uint16_t)(automatic&~bit);
        clone_stream_flush_endpoint(ep);
        USBHSD_UEP_TXCTRL(ep)=USBHS_UEP_T_TOG_DATA0|USBHS_UEP_T_RES_NAK;
        USBHSD->UEP_TX_TOG_AUTO=automatic;
    } else {
        const uint16_t automatic=USBHSD->UEP_RX_TOG_AUTO;
        USBHSD->UEP_RX_TOG_AUTO=(uint16_t)(automatic&~bit);
        clone_out_clear_halt(ep);
        *((volatile uint8_t *)&USBHSD->UEP1_RX_CTRL+(ep-1u)*4u)=USBHS_UEP_R_RES_ACK;
        USBHSD->UEP_RX_TOG_AUTO=automatic;
    }
}
static int control_request(uint8_t device,const uint8_t setup[8],uint8_t *data,uint16_t *length,uint32_t job)
{
    const uint8_t *descriptor=NULL;uint16_t size=0;
    if(setup[0]==0x82u && setup[1]==0u) {
        uint32_t irq=crit_enter();
        const uint8_t address=s_control_halt_ep;
        if(!clone_control_is_current(job) || !address || *length!=2u) {crit_exit(irq);return 1;}
        const uint8_t ep=(uint8_t)(address&15u);
        if(address&0x80u) data[0]=(USBHSD_UEP_TXCTRL(ep)&USBHS_UEP_T_RES_MASK)==USBHS_UEP_T_RES_STALL;
        else data[0]=(*((volatile uint8_t *)&USBHSD->UEP1_RX_CTRL+(ep-1u)*4u)&USBHS_UEP_R_RES_MASK)==USBHS_UEP_R_RES_STALL;
        data[1]=0;
        crit_exit(irq);
        return 0;
    }
    if(setup[0]==0xC0u && setup[4]==4u && setup[5]==0u) {
        descriptor = dev_hid_os_compat_desc(setup[1], 4u, &size);
        if(descriptor && size) {
            uint16_t copy = size > *length ? *length : size;
            if(s_mode==MODE_PASSTHROUGH &&
               !clone_ep0_pace_ready(&s_ep0_pacer,job,s_source_speed,copy,runtime_perf_now_us()))
                return CC_REQUEST_PENDING;
            memcpy(data,descriptor,copy);
            *length=copy;
            return 0;
        }
    }
    if(!control_descriptor_is_local(setup)) {
        const int result=clone_usb_step(device,setup,data,length,job);
        if(result==0 && ((setup[0]==0x02u && setup[1]==1u) || (setup[0]==0x01u && setup[1]==11u))) {
            uint32_t irq=crit_enter();
            if(clone_control_is_current(job)) {
                if(s_control_halt_ep)reset_cloned_endpoint(device,s_control_halt_ep,setup[4]);
                else cloned_interface(setup[4],1);
            }
            crit_exit(irq);
        }
        if(result==0 && setup[0]==0x21u && setup[1]==0x0Bu && setup[5]==0u) {
            uint32_t irq=crit_enter();
            if(clone_control_is_current(job)) {
                const uint8_t boot_on=(uint8_t)(setup[2]==0u);
                if(s_clone.mouse_iface_known && setup[4]==s_clone.mouse_iface)
                    clone_stream_set_boot_protocol(1u,boot_on);
                if(s_clone.kbd_iface_known && setup[4]==s_clone.kbd_iface)
                    clone_stream_set_boot_protocol(0u,boot_on);
            }
            crit_exit(irq);
        }
        return result;
    }
    if(setup[3]!=3u && (setup[2] || setup[5]))return 1;
    switch(setup[3]){
    case 1u:
        if(setup[4])return 1;
        descriptor=dev_hid_dev_desc();size=18;break;
    case 2u:
        if(setup[4])return 1;
        descriptor=dev_hid_cfg_desc(&size);break;
    case 3u: {
        const uint16_t language = (uint16_t)(setup[4] | ((uint16_t)setup[5] << 8));
        if (s_mode == MODE_PERF && setup[2] == s_serial_index)
            descriptor = dev_hid_string_desc(setup[2], &size);
        else if (setup[2] == 0xEEu && s_clone.os_str_present)
            descriptor = dev_hid_os_string_desc(&size);
        else if (setup[2] != 0xEEu)
            descriptor = clone_string_for_language(&s_clone, setup[2], language, &size);
        if (!descriptor) return clone_usb_step(device, setup, data, length, job);
        break;
    }
    case 0x21u:descriptor=dev_hid_hid_desc_for_iface(setup[4],&size);break;
    case 0x22u:
        descriptor=dev_hid_report_desc_for_iface(setup[4],&size);
        if (!descriptor && cloned_interface(setup[4],0) &&
            dev_hid_hid_desc_for_iface(setup[4],&size))
            return clone_usb_step(device,setup,data,length,job);
        break;
    default:return 1;
    }
    if(!descriptor || !size)return 1;
    if(size>*length)size=*length;
    if(s_mode==MODE_PASSTHROUGH &&
       !clone_ep0_pace_ready(&s_ep0_pacer,job,s_source_speed,size,runtime_perf_now_us()))
        return CC_REQUEST_PENDING;
    if(size)memcpy(data,descriptor,size);
    *length=size;return 0;
}
static void control_prime(void)
{
    clone_control_phase_t phase=clone_control_phase();uint16_t length;
    if(phase==CC_ERROR){
        USBHSD->UEP0_TX_CTRL=USBHS_UEP_T_RES_STALL;
        USBHSD->UEP0_RX_CTRL=USBHS_UEP_R_RES_STALL;
    }else if(clone_control_next_in(USBHS_EP0_Buf,&length)){
        USBHSD->UEP0_TX_LEN=length;
        USBHSD->UEP0_TX_CTRL=s_ep_tx_toggle|USBHS_UEP_T_RES_ACK;
        /* A host may terminate a control read early with a status OUT. */
        USBHSD->UEP0_RX_CTRL=USBHS_UEP_R_TOG_DATA1|USBHS_UEP_R_RES_ACK;
    }else if(phase==CC_OUT){
        USBHSD->UEP0_RX_CTRL=s_ep_rx_toggle|USBHS_UEP_R_RES_ACK;
    }else if(phase==CC_STATUS_OUT){
        USBHSD->UEP0_RX_CTRL=USBHS_UEP_R_TOG_DATA1|USBHS_UEP_R_RES_ACK;
    }
}
uint8_t dev_hid_control_setup(const uint8_t *packet)
{
    uint8_t setup[8],recipient,i;uint16_t index;
    s_usb_setup_count++;
    for(i=0;i<8u;i++)s_usb_last_setup[i]=packet[i];
    dev_hid_control_reset();
    if(s_mode==MODE_GAMEPAD){
        if((packet[0]&0x60u)!=0u ||
           (packet[0]==0x80u && packet[1]==6u && (packet[3]==6u || packet[3]==7u))){
            s_control_owned=1;s_ep_tx_toggle=USBHS_UEP_T_TOG_DATA1;s_ep_rx_toggle=USBHS_UEP_R_TOG_DATA1;
            USBHSD->UEP0_TX_CTRL=USBHS_UEP_T_RES_NAK;USBHSD->UEP0_RX_CTRL=USBHS_UEP_R_RES_NAK;
            clone_control_set_packet_size(64);clone_control_begin(254,1,packet,state_now_ms());return 1;
        }
        return 0;
    }
    if(!dev_hid_clone_active())return 0;
    const uint8_t clear_halt=(uint8_t)(packet[0]==0x02u && packet[1]==1u);
    const uint8_t get_halt=(uint8_t)(packet[0]==0x82u && packet[1]==0u);
    const uint8_t get_iface=(uint8_t)(packet[0]==0x81u && packet[1]==10u);
    const uint8_t set_iface=(uint8_t)(packet[0]==0x01u && packet[1]==11u);
    /* Cached descriptors need the same explicit packet/toggle/status handling
     * as proxied reads. In particular an 8-byte EP0 cannot use the demo's
     * fixed-HS descriptor continuation path. SET_ADDRESS/CONFIG stay in it. */
    if((packet[0]&0x60u)==0u && !clear_halt && !get_halt && !get_iface && !set_iface && !control_descriptor_is_local(packet) &&
       !(packet[0]==0x80u && packet[1]==6u && (packet[3]==15u ||
         (s_mode==MODE_PASSTHROUGH && (packet[3]==6u || packet[3]==7u)))))return 0;
    memcpy(setup,packet,8);recipient=(uint8_t)(setup[0]&0x1Fu);
    index=(uint16_t)(setup[4]|((uint16_t)setup[5]<<8));
    /* A keyboard added in performance mode belongs to Janus, not the mouse. */
    if(recipient==1u && s_clone.kbd_iface_injected && index==s_clone.kbd_iface_injected &&
       !control_descriptor_is_local(setup))return 0;
    s_control_owned=1;s_ep_tx_toggle=USBHS_UEP_T_TOG_DATA1;s_ep_rx_toggle=USBHS_UEP_R_TOG_DATA1;
    USBHSD->UEP0_TX_CTRL=USBHS_UEP_T_RES_NAK;USBHSD->UEP0_RX_CTRL=USBHS_UEP_R_RES_NAK;
    if((clear_halt || get_halt || get_iface || set_iface) && (setup[2] || setup[3] || setup[5] ||
         setup[6]!=(get_halt ? 2u : get_iface ? 1u : 0u) || setup[7])) goto reject;
    if((get_iface || set_iface) && !cloned_interface(setup[4],0))goto reject;
    if(recipient==2u){
        for(i=0;i<s_clone.ep_count;i++)if(index==(uint16_t)(s_clone.ep[i].our_ep|(s_clone.ep[i].is_in?0x80u:0u))){
            if(clear_halt || get_halt)s_control_halt_ep=(uint8_t)index;
            setup[4]=s_clone.ep[i].real_addr;setup[5]=0;break;
        }
        if(i==s_clone.ep_count)goto reject;
    }
    /* Allow both Boot(0) and Report(1) SET_PROTOCOL requests to forward to the
     * physical device; clone_stream adapts report synthesis upon device ACK. */
    if(setup[0]==0x21u && setup[1]==0x0Bu && (setup[2]>1u || setup[3] || setup[6] || setup[7]))goto reject;
    clone_control_set_packet_size(dev_hid_ep0_size());
    clone_control_begin(s_source_device,s_source_generation,setup,state_now_ms());control_prime();return 1;
reject:
    USBHSD->UEP0_TX_CTRL=USBHS_UEP_T_RES_STALL;
    USBHSD->UEP0_RX_CTRL=USBHS_UEP_R_RES_STALL;
    return 1;
}
uint8_t dev_hid_control_out(const uint8_t *data,uint16_t length)
{
    if(!s_control_owned)return 0;
    if(!length && (clone_control_phase()==CC_IN_FLIGHT || clone_control_phase()==CC_IN)){
        clone_control_abort();s_control_owned=0;return 1;
    }
    clone_control_out(data,length);s_ep_rx_toggle^=USBHS_UEP_R_TOG_DATA1;
    if(clone_control_phase()==CC_IDLE)s_control_owned=0;else control_prime();return 1;
}
uint8_t dev_hid_control_in_done(void)
{
    if(!s_control_owned)return 0;
    USBHSD->UEP0_TX_CTRL=(USBHSD->UEP0_TX_CTRL&~USBHS_UEP_T_RES_MASK)|USBHS_UEP_T_RES_NAK;
    clone_control_in_done();s_ep_tx_toggle^=USBHS_UEP_T_TOG_DATA1;
    if(clone_control_phase()==CC_IDLE)s_control_owned=0;else control_prime();return 1;
}

static int gamepad_control_request(uint8_t device,const uint8_t setup[8],uint8_t *data,uint16_t *length,uint32_t job)
{
    uint16_t n;(void)device;(void)job;n=gp_control(setup,data,*length);
    if(!n)return 0xFB;*length=n;return 0;
}
void dev_hid_task(void)
{
    if(s_reconfigure_pending)dev_hid_soft_reconnect();
    if(s_mode==MODE_GAMEPAD){
        clone_control_task(254,1,state_now_ms(),gamepad_control_request);
        if(s_control_owned){uint32_t cs=crit_enter();control_prime();crit_exit(cs);}
        s_enum=USBHS_DevEnumStatus!=0;return;
    }
    if(s_clone_on && (s_source_device!=host_hid_source_device() || s_source_generation!=host_hid_source_generation())){
        /* Disconnect/replacement invalidates both descriptors and pending data. */
        dev_hid_clear_clone();dev_hid_soft_reconnect();
        dispatch_async_event(EVT_CLONE_STATE,0u);
        link_log("clone source changed; reverted to local identity");
    }
    if(g_cfg.ident_mode==IDENT_CLONE && !s_clone_on && host_hid_source_generation() &&
       host_hid_source_generation()!=s_source_attempt){
        uint8_t ok=dev_hid_build_clone();dispatch_async_event(EVT_CLONE_STATE,ok);dev_hid_soft_reconnect();
    }
    clone_control_task(host_hid_source_device(),host_hid_source_generation(),state_now_ms(),control_request);
    if(s_control_owned){uint32_t cs=crit_enter();control_prime();crit_exit(cs);}
    if(dev_hid_clone_active()){
        uint8_t ep;
        extern uint8_t clone_usb_out(uint8_t,uint8_t,uint8_t *,uint16_t);
        /* Immediately arm idle IN endpoints when fresh physical packets arrived
         * during host_hid_task(), cutting asynchronous TIM5 beat latency. */
        if(s_enum && !s_reconfigure_pending && clone_stream_has_pending_data()){
            uint32_t cs=crit_enter();
            (void)dev_hid_emit();
            crit_exit(cs);
        }
        clone_out_task(state_now_ms(),clone_usb_out);
        for(ep=1;ep<=7;ep++){
            volatile uint8_t *control=(volatile uint8_t *)&USBHSD->UEP1_RX_CTRL+(ep-1u)*4u;
            uint32_t cs=crit_enter();
            if(clone_out_failed(ep))*control=(*control&~USBHS_UEP_R_RES_MASK)|USBHS_UEP_R_RES_STALL;
            else if(clone_out_ready(ep))*control=(*control&~USBHS_UEP_R_RES_MASK)|USBHS_UEP_R_RES_ACK;
            crit_exit(cs);
        }
    }
    /* 枚举状态由 USB 中断维护；这里只做状态同步与事件推送 */
    uint8_t now = (USBHS_DevEnumStatus != 0u) ? 1u : 0u;

    if (now != s_enum)
    {
        s_enum = now;
        hid_output_init(&s_output);
        dispatch_async_event(EVT_USB_ENUM, s_enum);
        link_log("usb enum %u", (unsigned)s_enum);
    }
    /* Capture only fixed fields in the IRQ. If enumeration stalls, print one
     * bounded diagnostic from the main loop, never from a USB transaction. */
    if(now)s_usb_wait_state=0u;
    else if(s_usb_wait_state==0u){s_usb_wait_since=state_now_ms();s_usb_wait_state=1u;}
    else if(s_usb_wait_state==1u && (uint32_t)(state_now_ms()-s_usb_wait_since)>=1500u){
        uint8_t last[8];uint32_t setups,resets,cs;
        s_usb_wait_state=2u;
        cs=crit_enter();
        setups=s_usb_setup_count;resets=s_usb_reset_count;
        memcpy(last,(const void *)s_usb_last_setup,sizeof(last));
        crit_exit(cs);
        link_log("usb enum timeout mode=%u spd=%u base=%02X mis=%02X ctl=%02X addr=%u rst=%lu setup=%lu",
                 (unsigned)s_mode,(unsigned)s_source_speed,(unsigned)USBHSD->BASE_MODE,
                 (unsigned)USBHSD->MIS_ST,(unsigned)USBHSD->CONTROL,(unsigned)USBHSD->DEV_AD,
                 (unsigned long)resets,(unsigned long)setups);
        link_log("usb last setup %02X %02X %02X %02X %02X %02X %02X %02X",
                 last[0],last[1],last[2],last[3],last[4],last[5],last[6],last[7]);
        link_log("usb ep0 mps=%u tx=%02X rx=%02X len=%u cc=%u",
                 (unsigned)dev_hid_ep0_size(),(unsigned)USBHSD->UEP0_TX_CTRL,
                 (unsigned)USBHSD->UEP0_RX_CTRL,(unsigned)USBHSD->UEP0_TX_LEN,
                 (unsigned)clone_control_phase());
    }
}

void dev_hid_set_rate(uint8_t rate)
{
    if(s_mode==MODE_GAMEPAD){g_cfg.rate=rate;s_rate=rate;tim_set_interval(HID_INTERVAL_1K);s_eff_interval=HID_INTERVAL_1K;return;}
    if (rate > RATE_8K) { rate = RATE_8K; }
    s_rate = rate;
    s_interval = dev_hid_interval_of(rate);
    /* ★ 透传模式下**不改描述符里的间隔**（保真），也不改输出节奏（跟随真设备）；
     *   性能模式才两样都改。 */
    if (s_mode != MODE_PASSTHROUGH)
    {
        usb_desc_set_interval((uint8_t)s_interval);
        s_eff_interval = (uint8_t)s_interval;
    }

    /* ★ 透传模式：**节奏跟着真设备**，set_rate 不能把它改成我们的档位
     *   （描述符里的间隔也没动，改了反而与描述符自相矛盾）。 */
    if (s_mode == MODE_PASSTHROUGH)
    {
        tim_set_interval(s_eff_interval);
    }
    else
    {
        /* 改 bInterval 需要重新枚举才对被控机生效 */
        tim_rate_init(rate);
    }
    if(s_clone_on && s_mode==MODE_PERF)dev_hid_build_clone();
    dev_hid_soft_reconnect();
}

void dev_hid_set_identity(uint16_t vid, uint16_t pid)
{
    /* ★ 只改两个字节：本函数可能被**中断**上下文调用（CMD_SET_IDENTITY），
     *   所以这里不做任何日志/格式化。日志由调用方在主循环里补。 */
    usb_desc_set_vidpid(vid, pid);
}

void dev_hid_get_identity(uint16_t *vid, uint16_t *pid)
{
    const uint8_t *identity=dev_hid_dev_desc();
    *vid = (uint16_t)identity[8] | ((uint16_t)identity[9] << 8);
    *pid = (uint16_t)identity[10] | ((uint16_t)identity[11] << 8);
}

void dev_hid_soft_reconnect(void)
{
    /* 软重连：断开 → 等被控机感知 → 重新挂上。
     * 用途：改了 VID/PID/bInterval 之后，让被控机重新枚举。
     * 这里用 USBHS 的 D+ 上拉控制（WCH 库里为 USBHS_Device_Init(DISABLE/ENABLE)）。 */
    /* ★ 先把"已枚举"标志清掉，再摘设备（2026-10-15 二轮审计）：
     *   否则这 20ms 里 TIM5 的 8K 中断还在往外发 —— 往一个已经被摘掉、
     *   还没重新初始化的控制器写端点寄存器，纯属不该发生的事；
     *   顺带还把"发出去的帧数"统计虚增了。
     *   这期间取走的位移不会丢：s_enum==0 时 dev_hid_emit() 直接返回，
     *   累积器与注入队列都留着。 */
    s_enum = 0u;
    USBHS_Device_Init(DISABLE);
    s_usb_setup_count=0;s_usb_reset_count=0;
    memset((void *)s_usb_last_setup,0,sizeof(s_usb_last_setup));
    s_usb_wait_since=state_now_ms();s_usb_wait_state=1u;
    {
        volatile uint32_t i;
        for (i = 0; i < 2000000u; i++) { __asm__ volatile("nop"); }  /* 约 20ms */
    }
    USBHS_Device_Init(ENABLE);

    /* ★ 重新使能设备会把端点配置重置成厂商栈那套（只有 EP0/EP1/EP2），
     *   所以这里必须再把克隆的端点补回去 —— 否则改一次身份/上报率之后，
     *   厂商接口的端点就又变成"没响应"了。 */
    dev_hid_arm_endpoints();
    s_reconfigure_pending=0;
}

uint8_t dev_hid_is_enumerated(void)
{
    return s_enum;
}

uint8_t dev_hid_get_interval(void)
{
    return (uint8_t)s_interval;
}

uint8_t dev_hid_get_rate(void)
{
    return s_rate;
}
