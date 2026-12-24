/**
 * @file    state.h
 * @brief   ★★ 架构核心 ★★  真实输入 / 注入输入 分离与合并
 *
 * 这是整个固件的架构支点，直接对应 Apotheosis 的模型：
 *
 *     真实输入(人手) ──► [屏蔽过滤] ──┐
 *                                      ├──► [合并] ──► HID 输出 → 被控机
 *     注入输入(程序) ────────────────┘
 *
 * 三条不可违背的规则（详见 docs/01-架构与Apotheosis对齐.md）：
 *
 *   R1. 屏蔽只作用于 real_*，绝不作用于 inj_*。
 *       屏蔽左键时，程序注入的左键必须照常发出。
 *
 *   R2. 轴屏蔽在合并之前过滤 real_* 的位移，且屏蔽状态**变化时立刻清掉该轴
 *       在 real_* 里待发的积压位移**。否则解除屏蔽后会补发一大步。
 *
 *   R3. real_* 与 inj_* 的报表分别可读（供上位机热键判定），
 *       即使某按键正被屏蔽，上位机依然看得到"人手到底按了什么"。
 */

#ifndef __STATE_H__
#define __STATE_H__

#include "app_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ===================================================================== */
/* 真实输入状态（唯一写入者是 USB Host 驱动）                              */
/* ===================================================================== */

typedef struct
{
    uint8_t  present;           /* bit0 = 真键盘在线，bit1 = 真鼠标在线    */
    uint8_t  online;            /* 是否有任一真实设备在线                  */

    /* 鼠标 */
    uint8_t  btn_mask;          /* 真实按键位（含被屏蔽的，原始值）        */
    int32_t  acc_dx;            /* 自上次取走后累积的 X 位移               */
    int32_t  acc_dy;            /* 自上次取走后累积的 Y 位移               */
    int32_t  acc_wheel;

    /* 键盘 */
    uint8_t  kbd_mod;           /* 真实修饰键（原始值）                    */
    uint8_t  kbd_keys[6];       /* 真实键码（原始值，前 6 键）             */
    uint8_t  kbd_bitmap[32];    /* 真实 256 位全键无冲位图（磁轴/NKRO 完整键态） */

    /* 用于变化的边沿检测（判断是否需要推送 ASYNC_*） */
    uint8_t  last_btn_mask;
    uint8_t  last_kbd_mod;
    uint8_t  last_kbd_keys[6];
    uint8_t  last_kbd_bitmap[32];
} state_real_t;

/* ===================================================================== */
/* 注入状态（唯一写入者是命令分发器）                                      */
/* ===================================================================== */

/**
 * @brief 位移段（CMD_MOVE_BATCH 用）
 *
 * 为什么单独排队而不是累加进 queue_dx/dy：
 *   Apotheosis 要求批量位移**逐段回放**，因为"求和会丢失中间轨迹，
 *   影响落点复现"。若直接把各段累加进累积器，在一个 HID 节拍里
 *   会被一次性取走，等价于求和 —— 那就没意义了。
 *   所以这里用一个小环形队列，每个 HID 节拍只弹一段进累积器。
 */
#define INJ_SEG_MAX     16u    /* 64-byte payload holds at most 15 segments */

typedef struct
{
    int16_t  dx;
    int16_t  dy;
} inj_seg_t;

typedef struct
{
    /* 位移段队列（逐段回放） */
    inj_seg_t seg[INJ_SEG_MAX];
    uint8_t   seg_head;
    uint8_t   seg_tail;
    uint16_t  seg_drop;         /* 队列满导致的丢弃数 */

    /* 鼠标按键（绝对态） */
    uint8_t  btn_mask;

    /* 键盘（绝对态） */
    uint8_t  kbd_mod;
    uint8_t  kbd_keys[6];

    /* 待发位移队列（累积器；受 smooth 细分影响） */
    int32_t  queue_dx;
    int32_t  queue_dy;
    int32_t  raw_dx;            /* MOVE_RAW bypasses smoothing */
    int32_t  raw_dy;
    int32_t  acc_wheel;

    /* --- CLICK：定时弹起 --- */
    uint8_t  click_btn;
    uint32_t click_deadline;    /* 绝对毫秒时刻 */
    uint8_t  has_click;

    /* --- ★ 点击调度（连点）：count 次点击，每次 hold + 间隔 gap --- */
    uint8_t  sched_btn;         /* 位掩码（一次只调度一个按键） */
    uint8_t  sched_left;        /* 还剩几次 */
    uint8_t  sched_down;        /* 当前这一次是否处于"按下"阶段 */
    uint16_t sched_hold;        /* 按下保持 ms */
    uint16_t sched_gap;         /* 两次点击之间的间隔 ms */
    uint32_t sched_deadline;
    uint8_t  has_sched;

    /* --- ★ 连发（turbo）：使能期间每 period 翻转该注入按键 --- */
    uint8_t  turbo_btn;
    uint16_t turbo_period;
    uint32_t turbo_deadline;
    uint8_t  turbo_down;

    /* --- ★ 多键点按的定时松开（CMD_KEY_MULTI action=2）---
     * 原来 action=2 只按下、**没有任何东西负责松开** —— 那几个键会一直按着，
     * 直到 2 秒的卡键保护兜底（还会把保护计数刷上去）。 */
    uint8_t  multi_keys[6];
    uint8_t  multi_mod;
    uint32_t multi_deadline;
    uint8_t  multi_active;

    /* --- ★ 静默点击（移动 → 点击 → 移回）：分阶段的状态机 --- */
    uint8_t  silent_btn;        /* ★ 静默点击自己的按键位（不能和调度复用！） */
    uint8_t  silent_repeat;     /* 在飞行中又来了请求 → 多做几次点击，位移照累计 */
    int32_t  silent_dx;         /* 移出的位移（移回时取反） */
    int32_t  silent_dy;
    uint8_t  silent_phase;      /* 0 空闲 / 1 已移出待按 / 2 按住中 / 3 待移回 */
    uint32_t silent_deadline;
    uint16_t silent_hold;

    /* --- KEY_TAP：定时弹起 --- */
    uint8_t  tap_mod;
    uint8_t  tap_key;
    uint32_t tap_deadline;      /* 绝对毫秒时刻 */
    uint8_t  tap_active;

    /* --- 卡键保护：持续态按下的起算时刻（0 = 未按下） --- */
    uint32_t btn_deadline;
    uint32_t kbd_deadline;

    /* 统计 */
    uint16_t drop_events;
    uint16_t unrepresentable;   /* ★ 无法表达的 pan/tilt 次数（诊断） */
} state_inj_t;

/* ===================================================================== */
/* 屏蔽配置（只作用于真实输入）                                            */
/* ===================================================================== */

typedef struct
{
    uint8_t  btn_mask;          /* 屏蔽哪些真实鼠标按键（位同 BTN_*）      */
    uint8_t  axis_mask;         /* bit0 屏蔽 X / bit1 屏蔽 Y / bit2 屏蔽滚轮（整个轴） */
    /* ★ 方向性屏蔽（对齐参考实现的 mx+/mx-/my+/my-/mw+/mw-）：
     *   bit0 X+ / bit1 X- / bit2 Y+ / bit3 Y- / bit4 W+ / bit5 W-。
     *   与 axis_mask 是**或**的关系：整轴屏蔽优先级更高，
     *   方向屏蔽用于"只挡一个方向"（例如只挡向右的漂移）。 */
    uint8_t  axis_dir_mask;
    uint8_t  kbd_all;           /* 1 = 屏蔽整个真实键盘                    */
    uint8_t  kbd_keymap[32];    /* 256 位图：按 HID keycode 屏蔽单个键     */
    uint32_t kbd_all_deadline;  /* kbd_all 的到期时刻（tick 数）           */
} state_mask_t;

/* ===================================================================== */
/* 透传模式与运行配置                                                      */
/* ===================================================================== */

typedef struct
{
    uint8_t  pass_mode;         /* PASS_*                                   */
    uint8_t  rate;              /* RATE_*                                   */
    uint8_t  smooth_on;
    uint8_t  smooth_steps;
    uint8_t  smooth_maxstep;    /* 细分时单周期单轴最大步长                 */
    uint8_t  sub_async;         /* 1 = 订阅按键异步上报                    */
    uint8_t  ident_mode;        /* IDENT_*                                 */
    uint16_t inject_timeout_ms; /* 断连保护（ms）                          */
    uint16_t kbd_hold_guard_ms; /* 注入键盘卡键保护（ms）                  */
} state_cfg_t;

/* ===================================================================== */
/* 合并输出（供 dev_hid 每个上报周期调用）                                  */
/* ===================================================================== */

typedef struct
{
    int16_t  dx;
    int16_t  dy;
    int8_t   wheel;
    uint8_t  btn_mask;
    uint8_t  kbd_mod;
    uint8_t  kbd_keys[6];
    uint8_t  kbd_bitmap[32];
    uint8_t  has_keyboard;      /* 键盘报表是否需要更新                    */
    uint8_t  has_mouse;         /* 鼠标报表是否需要更新                    */
    /* Exact consumed components allow rollback when a USB submission fails. */
    int32_t real_dx, real_dy, inj_dx, inj_dy, raw_dx, raw_dy;
    int16_t real_wheel, inj_wheel;
} state_out_t;

/* ===================================================================== */

extern state_real_t g_real;
extern state_inj_t  g_inj;
extern state_mask_t g_mask;
extern state_cfg_t  g_cfg;

void state_init(void);

/* ---- 真实输入写入（由 USB Host 驱动调用） ---- */

/** 累积真实鼠标位移（Host 每读到一帧就调一次） */
void state_real_set_gamepad(const uint8_t report[20]);
void state_real_gamepad(uint8_t report[20]);
void state_take_injected_output(state_out_t *out,uint32_t now_ms);
void state_real_add_move(int16_t dx, int16_t dy, int8_t wheel);

/** 更新真实鼠标按键（传入 HID 报表里的原始按键位） */
void state_real_set_buttons(uint8_t btn_mask);

/** 更新真实键盘状态 */
void state_real_set_keyboard(uint8_t mod, const uint8_t keys[6]);
void state_real_set_keyboard_nkro(uint8_t mod, const uint8_t keys[6], const uint8_t bitmap[32]);

/** 更新真实设备在线状态 */
void state_real_set_present(uint8_t which, uint8_t on);

/**
 * @brief USB 主机栈"还在服务真设备"的报活（每个主循环迭代调一次即可）
 *
 * 用途：透传侧的持续态兜底。真鼠标按住左键时被拔掉 / 主机栈卡死，
 * 若没有任何回调，g_real.btn_mask 会永久保持按下 —— 被控机上就是"一直按住"。
 * 判据刻意**不是**"多久没收到报表"（HID 只在变化时报表，按住不动本来就静默），
 * 而是"主机栈多久没能服务这个设备"。
 *
 * ★ 在 host_hid 侧接线之前（见 README §13.1）本函数无人调用，
 *   兜底因此处于"未武装"状态 —— 这是有意的：没有可靠的报活信号时，
 *   宁可不动真实输入，也不能凭空释放用户正按着的键。
 */
void state_real_note_alive(void);

/** 兜底释放被触发过几次（诊断用） */
uint8_t state_real_guard_trips(void);

/** 卡键保护强行释放注入键/按键的次数（诊断 + 由 main 转成 ASYNC_EVENT） */
uint8_t state_inj_guard_trips(void);

/* ---- 注入写入（由命令分发器调用） ---- */

void state_inj_add_move(int32_t dx, int32_t dy);
void state_inj_add_raw_move(int32_t dx, int32_t dy);

/**
 * @brief 把一个 HID 周期里**已经取走但没发出去**的位移放回注入队列
 *
 * 用途：dev_hid 在端点忙（上一次的包还没被被控机取走）时会放弃本周期，
 * 而 state_take_output() 已经把这些计数取走并清零 —— 不放回就是**永久丢失**。
 * 单位是无量纲的"整数鼠标计数"，此时真实与注入已合并、无法也无需再区分，
 * 整段放回不改变量纲与总量，只把"这一拍丢了"变成"下一拍再发"。
 */
void state_inj_return_move(int32_t dx, int32_t dy, int32_t wheel);

/**
 * @brief 注入一段**强制直达**位移（CMD_MOVE_RAW）
 * @note  与 state_inj_add_move 的区别只有一个：本函数入队的位移
 *        **不会被 smooth 细分摊开**，在下一个上报节拍一次发完。
 */
void state_inj_add_move_raw(int32_t dx, int32_t dy);

/** 入队一个位移段（CMD_MOVE_BATCH 用）；队列满则退化为累加并计数 */
void state_inj_add_segment(int16_t dx, int16_t dy);

/** 待回放的位移段数 */
uint8_t state_inj_pending_segments(void);
void state_inj_cancel_move(void);           /* CMD_CANCEL_MOVE */
void state_inj_set_buttons(uint8_t mask);
void state_inj_set_button(uint8_t bit, uint8_t down);
void state_inj_set_keyboard(uint8_t mod, const uint8_t keys[6]);
uint8_t state_inj_set_key(uint8_t key, uint8_t down);
void state_inj_add_wheel(int8_t delta);

/** 注册一次定时点击（固件内自动弹起） */
void state_inj_click(uint8_t btn, uint16_t down_ms);
/** 注册一次定时敲键（固件内自动弹起） */
uint8_t state_inj_tap(uint8_t mod, uint8_t key, uint16_t hold_ms);

/** 停火：清空注入位移队列 + 释放所有注入按键/键（不动真实输入） */
void state_inj_panic(void);

/**
 * @brief 上位机来了命令 —— 让两道"卡键保护"从现在重新计时
 *
 * 卡键保护的本意是"上位机崩了别让键卡死"，**不是**限制合法长按。
 * 主机侧用的是绝对态/边沿命令（只在状态变化时发一条），所以板子单方面
 * 松键后主机并不知道，下一次状态变化又会把"仍按下"的掩码发回来 ——
 * 按住 W 走路 / 按住右键开镜这种正常操作会被周期性打断。
 * 因此 dispatch 每收到一条命令就调本函数重置计时；只有命令真的断了才计满。
 */
void state_inj_note_cmd(void);

/* ---- 屏蔽设置（★ 内部会处理"变化时清积压"） ---- */

void state_mask_set_button(uint8_t btn, uint8_t on);
/** 整轴屏蔽：axis 0 = X / 1 = Y / 2 = 滚轮 */
void state_mask_set_axis(uint8_t axis, uint8_t on);
void state_mask_set_key(uint8_t hid_key, uint8_t on);
void state_mask_set_keyboard_all(uint16_t duration_ms);   /* 0 = 立即解除 */

/** 清掉所有屏蔽（退出运行时调用） */
void state_mask_clear_all(void);

/* ---- 运行配置 ---- */

void state_set_pass_mode(uint8_t mode);
void state_set_rate(uint8_t rate);
void state_set_smooth(uint8_t on, uint8_t steps, uint8_t maxstep);

/* ---- 时间基准 ---- */

/** 全局毫秒计数（由 state_tick_1ms 推进），供各模块统一取时刻 */
uint32_t state_now_ms(void);

/* ---- 周期任务 ---- */

/**
 * @brief  每 1ms 调用一次：推进时钟，处理 click/tap 到期、
 *         卡键保护、真实键盘屏蔽时效解除。
 */
void state_tick_1ms(void);

/**
 * @brief  每个 HID 上报周期调用一次：执行屏蔽过滤 + 合并，产出本周期要发的报表
 * @param  now_ms 当前毫秒计数
 * @note   调用后注入位移队列与真实位移累积器会被取走。
 *         若 g_cfg.smooth_on 且 steps > 1，位移会被限幅成一小步，
 *         剩余部分留在队列里，由后续周期继续发（见 smooth.c）。
 */
void state_take_output(state_out_t *out, uint32_t now_ms);
void state_take_output_limited(state_out_t *out, uint32_t now_ms, int16_t axis_limit);
void state_restore_mouse_output(const state_out_t *out);
void state_peek_keyboard(state_out_t *out);

/* ---- 供统计 / 上报使用 ---- */

/** 真实按键掩码（未过滤），上位机做热键判定用 */
uint8_t state_real_button_report(void);
/** 注入按键掩码 */
uint8_t state_inj_button_report(void);
/** 真实键盘修饰键（未过滤） */
uint8_t state_real_kbd_mod(void);
/** 真实键盘键码数组（未过滤），返回 6 字节指针 */
const uint8_t *state_real_kbd_keys(void);
/** 注入位移队列的溢出事件计数（供诊断） */
uint8_t state_inj_drop_events(void);

/* ---- ★ 三态查询（对齐参考实现的 km.left() -> 0/1/2/3）---- */

/**
 * @brief 某个鼠标按键当前的状态来源
 * @param button 1..5
 * @return 0 = 都没按 / 1 = 只有真实 / 2 = 只有注入 / 3 = 两者都有
 *
 * 为什么需要：排查"某个键为什么是按下状态"时，分不清是**你的手**还是**程序**按的。
 *   这是这套系统里最常见的"看不见"故障（卡键、抖动、屏蔽没生效）。
 */
uint8_t state_button_source(uint8_t button);

/**
 * @brief 某个 HID 键当前的状态来源（覆盖 6 个注入槽 + 真实键表 + 修饰位）
 * @param hid_key HID keycode（0x04..0xA4；修饰键 0xE0..0xE7 也支持）
 * @return 0 = 都没按 / 1 = 只有真实 / 2 = 只有注入 / 3 = 两者都有
 */
uint8_t state_key_source(uint8_t hid_key);

/* ---- ★ 点击调度 / 连发 / 静默点击 ---- */

/** 调度 count 次点击（每次按住 hold_ms，间隔 gap_ms）；count=0 等价于取消 */
void state_inj_click_sched(uint8_t button, uint8_t count, uint16_t hold_ms, uint16_t gap_ms);

/** 连发：button 1..5，period_ms = 每次按下/松开的间隔；period_ms=0 关闭 */
void state_inj_turbo(uint8_t button, uint16_t period_ms);

/** 静默点击：先移动 (dx,dy)，点击一次（按住 hold_ms），再移回原位 */
void state_inj_silent_click(int16_t dx, int16_t dy, uint8_t button, uint16_t hold_ms);

/**
 * @brief 方向性轴屏蔽
 * @param axis 6 = 滚轮 W+，7 = 滚轮 W-（X+/X-/Y+/Y- 用 state_mask_set_axis_dir）
 * @note 整轴屏蔽用 state_mask_set_axis：0 = X，1 = Y，2 = 滚轮
 */
void state_mask_set_axis_dir(uint8_t axis, uint8_t on);

/** 整轴屏蔽：axis 0 = X / 1 = Y / 2 = 滚轮 */

/* ---- ★ 多键组合 ---- */
/** 一次按下/释放/点按多个键（action: 0 按下, 1 释放, 2 点按） */
void state_inj_key_multi(const uint8_t *keys, uint8_t n, uint8_t mod, uint8_t action, uint16_t hold_ms);

/* ---- ★ 原始整帧（含 pan/tilt）---- */
/**
 * @brief 直接设定一整帧原始鼠标状态（绕过细分与累加器）
 * @note pan/tilt 只有在**当前生效的报表布局里有这两个字段**时才能发出去；
 *       没有的话会按"无法表达"计数并写日志（不静默丢）。
 */
void state_inj_raw_frame(uint8_t buttons, int16_t x, int16_t y, int8_t wheel,
                         int8_t pan, int8_t tilt);
/** 无法表达的 pan/tilt 次数（诊断） */
uint16_t state_inj_unrepresentable(void);

#ifdef __cplusplus
}
#endif
#endif /* __STATE_H__ */
