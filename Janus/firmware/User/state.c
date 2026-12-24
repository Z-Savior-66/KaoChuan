/**
 * @file    state.c
 * @brief   ★★ 架构核心 ★★  真实/注入 分离、屏蔽过滤、合并输出
 *
 * 本文件是"行为正确性"的关键，任何改动都必须重新对照
 * docs/01-架构与Apotheosis对齐.md 的 R1/R2/R3 三条规则。
 *
 * 时间基准：全局 g_now_ms 由 1ms 节拍维护，所有到期判断统一走它，
 *           避免各模块各自取时刻导致语义不一致。
 */

#include "state.h"
#include "crit.h"
#include <string.h>

/* ============================ 全局状态 ============================ */

static uint8_t s_real_gamepad[20];
void state_real_set_gamepad(const uint8_t report[20]){uint32_t cs=crit_enter();memcpy(s_real_gamepad,report,20);crit_exit(cs);}
void state_real_gamepad(uint8_t report[20]){uint32_t cs=crit_enter();memcpy(report,s_real_gamepad,20);crit_exit(cs);}
state_real_t g_real;
state_inj_t  g_inj;
state_mask_t g_mask;
state_cfg_t  g_cfg;

/** 全局毫秒计数（由 state_tick_1ms 推进） */
static uint32_t g_now_ms = 0u;

/* Absolute commands and timed commands own separate state. Each button and
 * each concurrent tap keeps its own release deadline; one timer cannot steal
 * a different hold or overwrite another timer's pending release. */
static uint8_t s_button_abs, s_click_active, s_keyboard_abs_mod;
static uint8_t s_keyboard_abs_keys[6];
static uint32_t s_click_deadline[5];
typedef struct { uint32_t deadline; uint8_t active, mod, key; } timed_key_t;
static timed_key_t s_taps[6];
/* ---- 透传侧的兜底（见 app_cfg.h 第 6 节） ---- */
static uint32_t s_real_alive_ms   = 0u;    /* 最近一次"主机栈还能服务真设备" */
static uint8_t  s_real_alive_seen = 0u;    /* 是否曾经报过活（没报活就不武装） */
static uint8_t  s_real_guard_trips = 0u;
static uint8_t  s_inj_guard_trips  = 0u;

/* ============================ 小工具 ============================ */

static uint8_t keys_equal(const uint8_t a[6], const uint8_t b[6])
{
    uint8_t i;
    for (i = 0; i < 6u; i++)
    {
        if (a[i] != b[i]) { return 0u; }
    }
    return 1u;
}

static void keys_copy(uint8_t dst[6], const uint8_t src[6])
{
    uint8_t i;
    for (i = 0; i < 6u; i++) { dst[i] = src[i]; }
}

static uint8_t keys_any(const uint8_t k[6])
{
    uint8_t i;
    for (i = 0; i < 6u; i++)
    {
        if (k[i] != 0u) { return 1u; }
    }
    return 0u;
}

/** 把 src 里的非零键并入 dst（去重，最多 6 槽，满则丢弃） */
static void keys_merge(uint8_t dst[6], const uint8_t src[6])
{
    uint8_t i, j, n;

    for (i = 0; i < 6u; i++)
    {
        uint8_t k = src[i];
        if (k == 0u) { continue; }

        for (j = 0; j < 6u; j++)
        {
            if (dst[j] == k) { break; }
        }
        if (j < 6u) { continue; }

        for (n = 0; n < 6u; n++)
        {
            if (dst[n] == 0u) { dst[n] = k; break; }
        }
        /* 满了就丢 —— 标准 HID 键盘报表只有 6 个槽位，无法更多 */
    }
}

/** 从 dst 中移除指定键 */
static void keys_remove(uint8_t dst[6], uint8_t key)
{
    uint8_t i;
    for (i = 0; i < 6u; i++)
    {
        if (dst[i] == key)
        {
            dst[i] = 0u;
            /* 保持紧凑（HID 键盘报表约定非零键靠前，顺序不敏感但紧凑更稳） */
            for (; i < 5u; i++) { dst[i] = dst[i + 1u]; }
            dst[5] = 0u;
            break;
        }
    }
}

static int16_t sat_i16(int32_t v)
{
    if (v >  32767) { return  32767; }
    if (v < -32767) { return -32767; }
    return (int16_t)v;
}

static uint8_t keys_contain(const uint8_t keys[6], uint8_t key)
{
    uint8_t i;
    if (key == 0u) { return 0u; }
    for (i = 0u; i < 6u; i++) { if (keys[i] == key) { return 1u; } }
    return 0u;
}

static void publish_injected_buttons(void)
{
    uint8_t i;
    g_inj.btn_mask = (uint8_t)(s_button_abs | s_click_active |
        ((g_inj.has_sched && g_inj.sched_down) ? g_inj.sched_btn : 0u) |
        (g_inj.turbo_down ? g_inj.turbo_btn : 0u) |
        ((g_inj.silent_phase == 2u) ? g_inj.silent_btn : 0u));
    g_inj.has_click = (uint8_t)(s_click_active != 0u);
    g_inj.click_btn = s_click_active;
    g_inj.click_deadline = 0u;
    for (i = 0u; i < 5u; i++)
    {
        if (s_click_active & (1u << i)) { g_inj.click_deadline = s_click_deadline[i]; break; }
    }
    if (!s_button_abs) { g_inj.btn_deadline = 0u; }
}

static void publish_injected_keyboard(void)
{
    uint8_t i, was = (uint8_t)(keys_any(g_inj.kbd_keys) || g_inj.kbd_mod != 0u);
    g_inj.kbd_mod = s_keyboard_abs_mod;
    keys_copy(g_inj.kbd_keys, s_keyboard_abs_keys);
    g_inj.tap_active = g_inj.tap_key = g_inj.tap_mod = 0u;
    g_inj.tap_deadline = 0u;
    for (i = 0u; i < 6u; i++)
    {
        uint8_t one[6] = {0};
        if (!s_taps[i].active) { continue; }
        one[0] = s_taps[i].key;
        keys_merge(g_inj.kbd_keys, one);
        g_inj.kbd_mod |= s_taps[i].mod;
        if (!g_inj.tap_active)
        {
            g_inj.tap_active = 1u;
            g_inj.tap_key = s_taps[i].key;
            g_inj.tap_mod = s_taps[i].mod;
            g_inj.tap_deadline = s_taps[i].deadline;
        }
    }
    if (g_inj.multi_active) {
        keys_merge(g_inj.kbd_keys, g_inj.multi_keys);
        g_inj.kbd_mod |= g_inj.multi_mod;
    }
    if (!was || (!keys_any(g_inj.kbd_keys) && !g_inj.kbd_mod)) { g_inj.kbd_deadline = 0u; }
}

static void clear_injected_owners(void)
{
    s_button_abs = s_click_active = s_keyboard_abs_mod = 0u;
    memset(s_keyboard_abs_keys, 0, sizeof(s_keyboard_abs_keys));
    memset(s_click_deadline, 0, sizeof(s_click_deadline));
    memset(s_taps, 0, sizeof(s_taps));
}

static int8_t sat_i8(int32_t v)
{
    if (v >  127) { return  127; }
    if (v < -127) { return -127; }
    return (int8_t)v;
}

/* ============================ 初始化 ============================ */

void state_init(void)
{
    clear_injected_owners();
    memset(&g_real, 0, sizeof(g_real));memset(s_real_gamepad,0,20);s_real_gamepad[1]=20;
    memset(&g_inj,  0, sizeof(g_inj));
    memset(&g_mask, 0, sizeof(g_mask));
    memset(&g_cfg,  0, sizeof(g_cfg));
    g_now_ms = 0u;

    g_cfg.pass_mode         = PASS_BOTH;
    g_cfg.rate              = HID_RATE_DEFAULT;
    g_cfg.smooth_on         = SMOOTH_DEFAULT_ON;
    g_cfg.smooth_steps      = SMOOTH_STEPS_DEFAULT;
    g_cfg.smooth_maxstep    = SMOOTH_MAXSTEP_DEFAULT;
    g_cfg.inject_timeout_ms = INJECT_IDLE_TIMEOUT_MS;
    g_cfg.kbd_hold_guard_ms = KBD_HOLD_GUARD_MS;
    g_cfg.sub_async         = 0u;
    g_cfg.ident_mode        = IDENT_DEFAULT;

    s_real_alive_ms    = 0u;
    s_real_alive_seen  = 0u;
    s_real_guard_trips = 0u;
    s_inj_guard_trips  = 0u;
}

uint32_t state_now_ms(void)
{
    return g_now_ms;
}

/* ============================ 真实输入写入 ============================ */

void state_real_add_move(int16_t dx, int16_t dy, int8_t wheel)
{
    /* ★ 临界区：本函数可能由主循环/USB Host 回调调用，而 TIM5 的 8K 节拍
     *   正在 state_take_output() 里读并清零 acc_* —— 不原子就会整段丢位移。 */
    uint32_t c = crit_enter();

    g_real.acc_dx    += dx;
    g_real.acc_dy    += dy;
    g_real.acc_wheel += wheel;

    /* 防御性饱和：正常流速下到不了，避免异常驱动把计数器撑爆 */
    if (g_real.acc_dx >  0x7FFF) { g_real.acc_dx =  0x7FFF; }
    if (g_real.acc_dx < -0x7FFF) { g_real.acc_dx = -0x7FFF; }
    if (g_real.acc_dy >  0x7FFF) { g_real.acc_dy =  0x7FFF; }
    if (g_real.acc_dy < -0x7FFF) { g_real.acc_dy = -0x7FFF; }
    if (g_real.acc_wheel >  127) { g_real.acc_wheel =  127; }
    if (g_real.acc_wheel < -127) { g_real.acc_wheel = -127; }

    crit_exit(c);
}

void state_real_set_buttons(uint8_t btn_mask)
{
    uint32_t c = crit_enter();
    g_real.btn_mask = (uint8_t)(btn_mask & 0x1Fu);
    crit_exit(c);
}

void state_real_set_keyboard(uint8_t mod, const uint8_t keys[6])
{
    /* 临界区：6 字节 copy 与 ISR 侧的 keys_merge 会撕裂出"幽灵按键" */
    uint8_t i;
    uint32_t c = crit_enter();
    g_real.kbd_mod = mod;
    keys_copy(g_real.kbd_keys, keys);
    memset(g_real.kbd_bitmap, 0, sizeof(g_real.kbd_bitmap));
    g_real.kbd_bitmap[0xE0u >> 3] = mod;
    for (i = 0u; i < 6u; i++)
    {
        uint8_t k = keys[i];
        if (k != 0u) { g_real.kbd_bitmap[k >> 3] |= (uint8_t)(1u << (k & 7u)); }
    }
    crit_exit(c);
}

void state_real_set_keyboard_nkro(uint8_t mod, const uint8_t keys[6], const uint8_t bitmap[32])
{
    uint8_t i;
    uint32_t c = crit_enter();
    g_real.kbd_mod = mod;
    keys_copy(g_real.kbd_keys, keys);
    if (bitmap != NULL)
    {
        memcpy(g_real.kbd_bitmap, bitmap, 32u);
    }
    else
    {
        memset(g_real.kbd_bitmap, 0, sizeof(g_real.kbd_bitmap));
    }
    g_real.kbd_bitmap[0xE0u >> 3] = mod;
    for (i = 0u; i < 6u; i++)
    {
        uint8_t k = keys[i];
        if (k != 0u) { g_real.kbd_bitmap[k >> 3] |= (uint8_t)(1u << (k & 7u)); }
    }
    crit_exit(c);
}

void state_real_note_alive(void)
{
    s_real_alive_ms   = g_now_ms;
    s_real_alive_seen = 1u;
}

uint8_t state_real_guard_trips(void)
{
    return s_real_guard_trips;
}

uint8_t state_inj_guard_trips(void)
{
    return s_inj_guard_trips;
}

void state_real_set_present(uint8_t which, uint8_t on)
{
    uint32_t c = crit_enter();

    if (on)
    {
        g_real.present |= which;
    }
    else
    {
        g_real.present = (uint8_t)(g_real.present & (uint8_t)~which);

        /* 设备掉线：立刻清掉它贡献的"持续态"，避免幽灵按键。
         * 位移累积是已发生的历史动作，保留 —— 掉了就是掉了，不该抹掉。 */
        if (which == 0x01u)
        {
            g_real.kbd_mod = 0u;
            memset(g_real.kbd_keys, 0, sizeof(g_real.kbd_keys));
            memset(g_real.kbd_bitmap, 0, sizeof(g_real.kbd_bitmap));
        }
        if(which==0x04u){memset(s_real_gamepad,0,20);s_real_gamepad[1]=20;}
        if (which == 0x02u)
        {
            g_real.btn_mask = 0u;
        }
    }
    g_real.online = (g_real.present != 0u) ? 1u : 0u;
    crit_exit(c);
}

/* ============================ 注入写入 ============================ */

void state_inj_add_move(int32_t dx, int32_t dy)
{
    /* ★ 临界区：命令从中断/主循环进来，而 TIM5 正在 take_output 里
     *   `queue_dx -= idx` —— 不原子就会把刚注入的修正整段写没。 */
    uint32_t c = crit_enter();

    g_inj.queue_dx += dx;
    g_inj.queue_dy += dy;

    /* 队列上限 ≈ 32767 像素，远超任何真实瞄准修正。
     * 超了就钳位并计数（由 ASYNC_EVENT EVT_DROPPED 上报）。 */
    if (g_inj.queue_dx >  0x7FFF) { g_inj.queue_dx =  0x7FFF; g_inj.drop_events++; }
    if (g_inj.queue_dx < -0x7FFF) { g_inj.queue_dx = -0x7FFF; g_inj.drop_events++; }
    if (g_inj.queue_dy >  0x7FFF) { g_inj.queue_dy =  0x7FFF; g_inj.drop_events++; }
    if (g_inj.queue_dy < -0x7FFF) { g_inj.queue_dy = -0x7FFF; g_inj.drop_events++; }

    crit_exit(c);
}

/** 把已取走但**没发出去**的位移放回注入队列（端点忙时的补偿，见 dev_hid.c）
 *
 * 为什么可以整体放回：到这里时"真实"与"注入"已经合并成同一单位的整数鼠标
 * 计数（state_out_t.dx 就是计数），放回不改变量纲、也不改变总量，
 * 只把"这一拍没发出去"变成"下一拍再发"。 */
void state_inj_return_move(int32_t dx, int32_t dy, int32_t wheel)
{
    uint32_t c = crit_enter();

    /* 先对 wheel 自身饱和，再做 8 位转换 —— 直接把 int32 强转 int8 会先截断
     * （200 → -56），那是"回绕"而不是"饱和"。 */
    if (wheel >  127) { wheel =  127; }
    if (wheel < -127) { wheel = -127; }

    g_inj.queue_dx += dx;
    g_inj.queue_dy += dy;
    g_inj.acc_wheel += (int8_t)wheel;

    if (g_inj.queue_dx >  0x7FFF) { g_inj.queue_dx =  0x7FFF; g_inj.drop_events++; }
    if (g_inj.queue_dx < -0x7FFF) { g_inj.queue_dx = -0x7FFF; g_inj.drop_events++; }
    if (g_inj.queue_dy >  0x7FFF) { g_inj.queue_dy =  0x7FFF; g_inj.drop_events++; }
    if (g_inj.queue_dy < -0x7FFF) { g_inj.queue_dy = -0x7FFF; g_inj.drop_events++; }
    if (g_inj.acc_wheel >  127) { g_inj.acc_wheel =  127; }
    if (g_inj.acc_wheel < -127) { g_inj.acc_wheel = -127; }

    crit_exit(c);
}

void state_inj_add_move_raw(int32_t dx, int32_t dy)
{
    uint32_t c = crit_enter();

    g_inj.raw_dx += dx;
    g_inj.raw_dy += dy;

    if (g_inj.raw_dx >  0x7FFF) { g_inj.raw_dx =  0x7FFF; g_inj.drop_events++; }
    if (g_inj.raw_dx < -0x7FFF) { g_inj.raw_dx = -0x7FFF; g_inj.drop_events++; }
    if (g_inj.raw_dy >  0x7FFF) { g_inj.raw_dy =  0x7FFF; g_inj.drop_events++; }
    if (g_inj.raw_dy < -0x7FFF) { g_inj.raw_dy = -0x7FFF; g_inj.drop_events++; }

    crit_exit(c);
}

void state_inj_add_segment(int16_t dx, int16_t dy)
{
    uint32_t c = crit_enter();
    uint8_t next = (uint8_t)((g_inj.seg_head + 1u) % INJ_SEG_MAX);

    if (next == g_inj.seg_tail)
    {
        /* 队列满：退化为累加（保住总量），并计数。
         * 正常使用下 8 段足够；上位机若一次发超长批量，
         * 后续段会被合并而不是丢失。 */
        g_inj.seg_drop++;
        /* 退化累加也要饱和（与 state_inj_add_move 同口径）：
         * 否则一串超长批量可以把 int32 队列加到回绕成反方向。 */
        g_inj.queue_dx += dx;
        g_inj.queue_dy += dy;
        if (g_inj.queue_dx >  0x7FFF) { g_inj.queue_dx =  0x7FFF; g_inj.drop_events++; }
        if (g_inj.queue_dx < -0x7FFF) { g_inj.queue_dx = -0x7FFF; g_inj.drop_events++; }
        if (g_inj.queue_dy >  0x7FFF) { g_inj.queue_dy =  0x7FFF; g_inj.drop_events++; }
        if (g_inj.queue_dy < -0x7FFF) { g_inj.queue_dy = -0x7FFF; g_inj.drop_events++; }
        crit_exit(c);
        return;
    }
    g_inj.seg[g_inj.seg_head].dx = dx;
    g_inj.seg[g_inj.seg_head].dy = dy;
    g_inj.seg_head = next;
    crit_exit(c);
}

void state_inj_add_raw_move(int32_t dx, int32_t dy)
{
    g_inj.raw_dx += dx;
    g_inj.raw_dy += dy;
    if (g_inj.raw_dx > 32767) { g_inj.raw_dx = 32767; g_inj.drop_events++; }
    if (g_inj.raw_dx < -32768) { g_inj.raw_dx = -32768; g_inj.drop_events++; }
    if (g_inj.raw_dy > 32767) { g_inj.raw_dy = 32767; g_inj.drop_events++; }
    if (g_inj.raw_dy < -32768) { g_inj.raw_dy = -32768; g_inj.drop_events++; }
}

uint8_t state_inj_pending_segments(void)
{
    if (g_inj.seg_head >= g_inj.seg_tail)
    {
        return (uint8_t)(g_inj.seg_head - g_inj.seg_tail);
    }
    return (uint8_t)(INJ_SEG_MAX - g_inj.seg_tail + g_inj.seg_head);
}

void state_inj_cancel_move(void)
{
    uint32_t c = crit_enter();
    /* 只清"待发"的位移。已经发出去的撤不回 —— 与 Apotheosis 的
     * "已经实际发出的移动无法撤回，仍记录给 Smith 制动"语义一致。 */
    g_inj.queue_dx = 0;
    g_inj.queue_dy = 0;
    g_inj.raw_dx = g_inj.raw_dy = 0;
    /* 段队列一并清掉：cancelMove 的语义是"清空待发位移" */
    g_inj.seg_head = 0u;
    g_inj.seg_tail = 0u;

    /* ★★ 静默点击的"移回"依赖它自己移出去的位移还留在 raw 里。
     *   位移既然被清空了，就必须**同时取消这次静默点击的移回段** ——
     *   否则后面那一步会变成凭空反向移动（净漂移）。
     *   已经发出去的那一段同样撤不回（与上面同一条语义）。 */
    if (g_inj.silent_phase != 0u)
    {
        g_inj.silent_phase = 0u;
        g_inj.silent_repeat = 0u;
        g_inj.silent_dx = 0;
        g_inj.silent_dy = 0;
    }
    crit_exit(c);
}

/**
 * @brief 固件自己在管的按键位（点击 / 调度 / 连发 / 静默点击）
 *
 * 绝对态命令（BUTTON_ABS / 整帧原始）**不能覆盖**这些位：那些自动化由固件的
 * 状态机负责按下与松开，被外面覆写会让状态机与真实输出对不上
 * （表现为"点了停火/发了绝对态，之后按键自己又动一下"）。
 * 要取消它们请用各自的显式关闭（count=0 / period=0 / 停火）。
 */
static uint8_t inj_managed_btn_mask(void)
{
    uint8_t m = 0u;
    if (g_inj.has_click)      { m |= g_inj.click_btn; }
    if (g_inj.has_sched)      { m |= g_inj.sched_btn; }
    if (g_inj.turbo_btn != 0u) { m |= g_inj.turbo_btn; }
    if (g_inj.silent_phase != 0u) { m |= g_inj.silent_btn; }
    return m;
}

void state_inj_set_buttons(uint8_t mask)
{
    uint32_t ownership_irq = crit_enter();
    mask = (uint8_t)(mask & 0x1Fu);
    if (!s_button_abs || !mask) { g_inj.btn_deadline = 0u; }
    s_button_abs = mask;
    /* ABS is authoritative, including taking ownership of a timed hold. */
    s_click_active = 0u;
    publish_injected_buttons();
    crit_exit(ownership_irq);
}

void state_inj_set_button(uint8_t bit, uint8_t down)
{
    uint32_t ownership_irq = crit_enter();
    if (!s_button_abs) { g_inj.btn_deadline = 0u; }
    bit &= 0x1Fu;
    s_button_abs = down ? (uint8_t)(s_button_abs | bit) : (uint8_t)(s_button_abs & (uint8_t)~bit);
    s_click_active &= (uint8_t)~bit;
    publish_injected_buttons();
    crit_exit(ownership_irq);
}

void state_inj_set_keyboard(uint8_t mod, const uint8_t keys[6])
{
    uint32_t ownership_irq = crit_enter();
    s_keyboard_abs_mod = mod;
    keys_copy(s_keyboard_abs_keys, keys);
    memset(s_taps, 0, sizeof(s_taps));
    publish_injected_keyboard();
    crit_exit(ownership_irq);
}

uint8_t state_inj_set_key(uint8_t key, uint8_t down)
{
    uint32_t ownership_irq = crit_enter();
    uint8_t i;
    if (key >= 0xE0u && key <= 0xE7u)
    {
        uint8_t bit = (uint8_t)(1u << (key - 0xE0u));
        s_keyboard_abs_mod = down ? (uint8_t)(s_keyboard_abs_mod | bit) :
                                  (uint8_t)(s_keyboard_abs_mod & (uint8_t)~bit);
        for (i = 0u; i < 6u; i++)
        {
            s_taps[i].mod &= (uint8_t)~bit;
            if (!s_taps[i].mod && !s_taps[i].key) { s_taps[i].active = 0u; }
        }
    }
    else
    {
        if (!key) { { uint8_t ownership_result = 1u; crit_exit(ownership_irq); return ownership_result; } }
        if (down && !keys_contain(s_keyboard_abs_keys, key))
        {
            if (!keys_contain(g_inj.kbd_keys, key) && keys_any(g_inj.kbd_keys))
            {
                for (i = 0u; i < 6u && g_inj.kbd_keys[i] != 0u; i++) { }
                if (i == 6u) { { uint8_t ownership_result = 0u; crit_exit(ownership_irq); return ownership_result; } }
            }
            for (i = 0u; i < 6u && s_keyboard_abs_keys[i] != 0u; i++) { }
            if (i == 6u) { { uint8_t ownership_result = 0u; crit_exit(ownership_irq); return ownership_result; } }
            s_keyboard_abs_keys[i] = key;
        }
        if (!down)
        {
            for (i = 0u; i < 6u; i++) { if (s_keyboard_abs_keys[i] == key) { s_keyboard_abs_keys[i] = 0u; } }
        }
        for (i = 0u; i < 6u; i++)
        {
            if (s_taps[i].key == key) { s_taps[i].key = 0u; }
            if (!s_taps[i].mod && !s_taps[i].key) { s_taps[i].active = 0u; }
        }
    }
    publish_injected_keyboard();
    { uint8_t ownership_result = 1u; crit_exit(ownership_irq); return ownership_result; }
    crit_exit(ownership_irq);
}

void state_inj_add_wheel(int8_t delta)
{
    uint32_t c = crit_enter();
    g_inj.acc_wheel += delta;
    if (g_inj.acc_wheel >  127) { g_inj.acc_wheel =  127; }
    if (g_inj.acc_wheel < -127) { g_inj.acc_wheel = -127; }
    crit_exit(c);
}

void state_inj_click(uint8_t btn, uint16_t down_ms)
{
    uint32_t ownership_irq = crit_enter();
    uint8_t i;
    if (down_ms == 0u) { down_ms = 1u; }

    btn = (uint8_t)(btn & 0x1Fu);
    for (i = 0u; i < 5u; i++)
    {
        if (btn & (1u << i)) { s_click_deadline[i] = g_now_ms + down_ms; }
    }
    s_click_active |= btn;
    publish_injected_buttons();
    crit_exit(ownership_irq);
}

uint8_t state_inj_tap(uint8_t mod, uint8_t key, uint16_t hold_ms)
{
    uint32_t ownership_irq = crit_enter();
    uint8_t i, slot = 6u;
    if (hold_ms == 0u) { hold_ms = 1u; }
    if (key >= 0xE0u && key <= 0xE7u) { mod |= (uint8_t)(1u << (key - 0xE0u)); key = 0u; }
    if (key && !keys_contain(g_inj.kbd_keys, key))
    {
        for (i = 0u; i < 6u && g_inj.kbd_keys[i] != 0u; i++) { }
        if (i == 6u) { { uint8_t ownership_result = 0u; crit_exit(ownership_irq); return ownership_result; } }
    }
    for (i = 0u; i < 6u; i++)
    {
        if (s_taps[i].active && s_taps[i].key == key && s_taps[i].mod == mod) { slot = i; break; }
        if (!s_taps[i].active && slot == 6u) { slot = i; }
    }
    if (slot == 6u) { { uint8_t ownership_result = 0u; crit_exit(ownership_irq); return ownership_result; } }
    s_taps[slot].key = key; s_taps[slot].mod = mod;
    s_taps[slot].active = 1u; s_taps[slot].deadline = g_now_ms + hold_ms;
    publish_injected_keyboard();
    { uint8_t ownership_result = 1u; crit_exit(ownership_irq); return ownership_result; }
    crit_exit(ownership_irq);
}

void state_inj_panic(void)
{
    uint32_t ownership_irq = crit_enter();
    clear_injected_owners();
    g_inj.has_sched = g_inj.sched_left = g_inj.sched_down = 0u;
    g_inj.turbo_btn = g_inj.turbo_down = 0u;
    g_inj.multi_active = 0u;
    g_inj.silent_phase = g_inj.silent_repeat = 0u;
    /* 停火：清注入位移 + 释放所有注入的按键与键。
     * ★ 绝不动 g_real —— 用户的真实操作必须继续可用。 */
    g_inj.queue_dx = 0;
    g_inj.queue_dy = 0;
    g_inj.raw_dx = g_inj.raw_dy = 0;
    g_inj.seg_head = 0u;
    g_inj.seg_tail = 0u;
    g_inj.acc_wheel = 0;
    g_inj.btn_mask = 0u;
    g_inj.btn_deadline = 0u;
    g_inj.kbd_mod = 0u;
    memset(g_inj.kbd_keys, 0, sizeof(g_inj.kbd_keys));
    g_inj.kbd_deadline = 0u;
    g_inj.click_btn = 0u;
    g_inj.click_deadline = 0u;
    g_inj.has_click = 0u;
    g_inj.tap_key = 0u;
    g_inj.tap_mod = 0u;
    g_inj.tap_deadline = 0u;
    g_inj.tap_active = 0u;
    crit_exit(ownership_irq);
}

/* ============================ 屏蔽设置（★ R2 落点） ============================ */

/**
 * @brief 屏蔽某个真实鼠标按键
 * @param btn 按键号 **1..5**（1=左 2=右 3=中 4=侧1 5=侧2），与 CMD_MASK_BUTTON
 *            的 payload 约定一致（proto.h: `u8 btn(1..5), u8 on`），
 *            也与 CMD_BUTTON_SINGLE / CMD_CLICK 的编号方式一致。
 *
 * ★★ 2026-10-15 修复：这里曾经把入参**当成位掩码**直接用（`bit = btn & 0x1F`），
 *    于是 3/5 号按键会屏蔽错键：
 *        发 3（想屏蔽中键）→ 实际屏蔽 左|右
 *        发 4（想屏蔽侧1）→ 实际屏蔽 中键
 *        发 5（想屏蔽侧2）→ 实际屏蔽 左|中
 *    只有 1/2 号"恰好"正确，而当时的单元测试只测了 1 号，所以 1022 项全绿。
 *    现在统一按"按键号 → 位"转换，并且与帧格式的文档约定一致。
 */
void state_mask_set_button(uint8_t btn, uint8_t on)
{
    uint8_t bit;
    uint32_t c;

    if (btn < 1u || btn > 5u) { return; }       /* 只认 1..5，不接受位掩码形式 */
    bit = (uint8_t)(1u << (btn - 1u));

    c = crit_enter();
    if (on)
    {
        g_mask.btn_mask = (uint8_t)(g_mask.btn_mask | bit);
    }
    else
    {
        g_mask.btn_mask = (uint8_t)(g_mask.btn_mask & (uint8_t)~bit);
    }
    crit_exit(c);
    /* 按键屏蔽只影响"透传出去的按键位"，不涉及位移累积，无需清积压。
     * ★ 也绝不修改 g_real.btn_mask —— 上位机必须始终能看到真实值（R3）。 */
}

/**
 * @brief 方向性轴屏蔽（axis 2..5 = X+ / X- / Y+ / Y-）
 *
 * ★ 与整轴屏蔽一样：**开关变化时立刻清掉该方向已积压的真实位移** ——
 *   否则解除瞬间会把屏蔽期间攒下的位移一次性吐出去（被控机上就是"突然飘一段"）。
 *   这是 R2 的纪律，方向性屏蔽必须同样遵守。
 */
/* ===================================================================== */
/* ★ 三态查询（真实 / 注入 / 两者）                                        */
/* ===================================================================== */

uint8_t state_button_source(uint8_t button)
{
    uint8_t bit, r, i, src = 0u;
    uint32_t c;

    if (button < 1u || button > 5u) { return 0u; }
    bit = (uint8_t)(1u << (button - 1u));

    c = crit_enter();
    r = (uint8_t)((g_real.btn_mask & bit) ? 1u : 0u);
    i = (uint8_t)((g_inj.btn_mask & bit) ? 1u : 0u);
    crit_exit(c);

    if (r) { src |= 0x01u; }
    if (i) { src |= 0x02u; }
    return src;      /* 0 none / 1 physical / 2 injected / 3 both */
}

uint8_t state_key_source(uint8_t hid_key)
{
    uint8_t r = 0u, i = 0u, k;
    uint32_t c;

    c = crit_enter();

    /* 真实键盘：修饰位（0xE0..0xE7 ↔ mod 的 bit0..7）与 6 个键槽 */
    if (hid_key >= 0xE0u && hid_key <= 0xE7u)
    {
        r = (uint8_t)((g_real.kbd_mod & (uint8_t)(1u << (hid_key - 0xE0u))) ? 1u : 0u);
    }
    else
    {
        for (k = 0u; k < 6u; k++)
        {
            if (g_real.kbd_keys[k] == hid_key && hid_key != 0u) { r = 1u; }
        }
        if (!r && hid_key != 0u && (g_real.kbd_bitmap[hid_key >> 3] & (1u << (hid_key & 7u))))
        {
            r = 1u;
        }
        /* ★ 刻意**不**按屏蔽表过滤：这里回答的是"物理上有没有按下"。
         *   （参考实现的 km.isdown() 也是物理态。）"被屏蔽所以游戏机看不到"
         *   是另外一层信息，上位机自己知道屏蔽状态，两者混在一起反而查不清问题。 */
    }

    /* 注入键盘：同样两种位置 */
    if (hid_key >= 0xE0u && hid_key <= 0xE7u)
    {
        i = (uint8_t)((g_inj.kbd_mod & (uint8_t)(1u << (hid_key - 0xE0u))) ? 1u : 0u);
    }
    else
    {
        for (k = 0u; k < 6u; k++)
        {
            if (g_inj.kbd_keys[k] == hid_key && hid_key != 0u) { i = 1u; }
        }
    }

    crit_exit(c);

    return (uint8_t)((r ? 0x01u : 0u) | (i ? 0x02u : 0u));
}

/* ===================================================================== */
/* ★ 点击调度 / 连发 / 静默点击                                            */
/* ===================================================================== */

void state_inj_click_sched(uint8_t button, uint8_t count, uint16_t hold_ms, uint16_t gap_ms)
{
    uint32_t c;

    if (button < 1u || button > 5u) { return; }

    c = crit_enter();
    if (count == 0u)
    {
        g_inj.has_sched = 0u;
        g_inj.sched_left = 0u;
        g_inj.btn_mask = (uint8_t)(g_inj.btn_mask & (uint8_t)~g_inj.sched_btn);
        g_inj.sched_btn = 0u;
    }
    else
    {
        g_inj.sched_btn   = (uint8_t)(1u << (button - 1u));
        g_inj.sched_left  = count;
        g_inj.sched_down  = 0u;
        g_inj.sched_hold  = (hold_ms == 0u) ? 1u : hold_ms;
        g_inj.sched_gap   = gap_ms;
        g_inj.sched_deadline = g_now_ms;      /* 立刻开始第一次 */
        g_inj.has_sched   = 1u;
    }
    crit_exit(c);
}

void state_inj_turbo(uint8_t button, uint16_t period_ms)
{
    uint32_t c;

    if (button < 1u || button > 5u) { return; }

    c = crit_enter();
    if (period_ms == 0u)
    {
        /* ★ 关连发时必须**把键松开**：如果此刻正好停在"按下"那一拍，
         *   只清 turbo_btn 会把这个注入按键**永久按着**（要等 5 秒的卡键保护兜底）。 */
        if (g_inj.turbo_down != 0u && g_inj.turbo_btn != 0u)
        {
            g_inj.btn_mask = (uint8_t)(g_inj.btn_mask & (uint8_t)~g_inj.turbo_btn);
        }
        g_inj.turbo_btn = 0u;
        g_inj.turbo_period = 0u;
        g_inj.turbo_down = 0u;
    }
    else
    {
        g_inj.turbo_btn    = (uint8_t)(1u << (button - 1u));
        g_inj.turbo_period = period_ms;
        g_inj.turbo_deadline = (uint32_t)(g_now_ms + period_ms);
        g_inj.turbo_down   = 0u;
    }
    crit_exit(c);
}

void state_inj_silent_click(int16_t dx, int16_t dy, uint8_t button, uint16_t hold_ms)
{
    uint32_t c;

    if (button < 1u || button > 5u) { return; }

    c = crit_enter();
    /* 移出去（走 raw 通道：不受细分影响，一帧发完） */
    g_inj.raw_dx = (int32_t)g_inj.raw_dx + dx;
    g_inj.raw_dy = (int32_t)g_inj.raw_dy + dy;

    /* ★ 位移**累计**：移回时必须把总位移还回去（原来是直接覆盖 →
     *   飞行中再来一次就会把上一次的"移出去"永久留成净漂移）。 */
    g_inj.silent_dx = (int32_t)g_inj.silent_dx + dx;
    g_inj.silent_dy = (int32_t)g_inj.silent_dy + dy;
    g_inj.silent_hold  = (hold_ms == 0u) ? 1u : hold_ms;

    /* ★ 用**自己**的按键位：原来复用 sched_btn，会和连点调度互相踩
     *   （两边的按下/松开把对方的位清掉）。 */
    g_inj.silent_btn   = (uint8_t)(1u << (button - 1u));

    if (g_inj.silent_phase == 0u)
    {
        g_inj.silent_phase = 1u;             /* 已移出，等下一拍按下 */
        g_inj.silent_deadline = (uint32_t)(g_now_ms + 1u);
    }
    else
    {
        /* ★ 上一次还没走完就来了新的：**不重置状态机**，只多补一次点击。
         *   净位移为 0 这条不变量必须始终成立。 */
        if (g_inj.silent_repeat < 8u) { g_inj.silent_repeat++; }
    }
    crit_exit(c);
}

/* 1ms 节拍里的推进（state_tick_1ms 调用；已在临界区内） */
/**
 * @brief 连点调度 / 连发 / 静默点击的推进（**只在 TIM4 中断里调用**）
 *
 * ★ 这里刻意**不**再进临界区：本工程没有中断嵌套，中断不可能被主循环打断，
 *   所以只要"主循环侧的写全部在临界区里"（本项目纪律），这里就是原子的。
 *   反过来，主循环那些临界区会挡住本函数 —— 这正是我们要的互斥。
 *   ⚠️ 因此本函数的**唯一合法调用者**是 state_tick_1ms()，不要从主循环调它。
 */
static void tick_sched_turbo_silent(void)
{
    /* ---- 点击调度 ---- */
    if (g_inj.has_sched && (int32_t)(g_now_ms - g_inj.sched_deadline) >= 0)
    {
        if (g_inj.sched_down != 0u)
        {
            /* 松开 → 排下一次 */
            g_inj.btn_mask = (uint8_t)(g_inj.btn_mask & (uint8_t)~g_inj.sched_btn);
            g_inj.sched_down = 0u;
            g_inj.sched_left = (uint8_t)(g_inj.sched_left - 1u);
            if (g_inj.sched_left == 0u)
            {
                g_inj.has_sched = 0u;
            }
            else
            {
                g_inj.sched_deadline = (uint32_t)(g_now_ms + g_inj.sched_gap);
            }
        }
        else
        {
            g_inj.btn_mask = (uint8_t)(g_inj.btn_mask | g_inj.sched_btn);
            g_inj.sched_down = 1u;
            g_inj.sched_deadline = (uint32_t)(g_now_ms + g_inj.sched_hold);
        }
    }

    /* ---- 连发 ---- */
    if (g_inj.turbo_btn != 0u && (int32_t)(g_now_ms - g_inj.turbo_deadline) >= 0)
    {
        if (g_inj.turbo_down != 0u)
        {
            g_inj.btn_mask = (uint8_t)(g_inj.btn_mask & (uint8_t)~g_inj.turbo_btn);
            g_inj.turbo_down = 0u;
        }
        else
        {
            g_inj.btn_mask = (uint8_t)(g_inj.btn_mask | g_inj.turbo_btn);
            g_inj.turbo_down = 1u;
        }
        g_inj.turbo_deadline = (uint32_t)(g_now_ms + g_inj.turbo_period);
    }

    /* ---- 静默点击：移动 → 按下 → 松开 → 移回 ---- */
    if (g_inj.silent_phase != 0u && (int32_t)(g_now_ms - g_inj.silent_deadline) >= 0)
    {
        switch (g_inj.silent_phase)
        {
        case 1u:      /* 已移出 → 按下（用**自己**的按键位，别碰连点调度的） */
            g_inj.btn_mask = (uint8_t)(g_inj.btn_mask | g_inj.silent_btn);
            g_inj.silent_phase = 2u;
            g_inj.silent_deadline = (uint32_t)(g_now_ms + g_inj.silent_hold);
            break;
        case 2u:      /* 按住结束 → 松开 */
            g_inj.btn_mask = (uint8_t)(g_inj.btn_mask & (uint8_t)~g_inj.silent_btn);
            /* ★ 飞行中又来过请求 → 再点一次（位移已经在 silent_dx/dy 里累计好了），
             *   这样"净位移为 0"始终成立。 */
            if (g_inj.silent_repeat > 0u)
            {
                g_inj.silent_repeat = (uint8_t)(g_inj.silent_repeat - 1u);
                g_inj.silent_phase = 1u;
                g_inj.silent_deadline = (uint32_t)(g_now_ms + 1u);
            }
            else
            {
                g_inj.silent_phase = 3u;
                g_inj.silent_deadline = (uint32_t)(g_now_ms + 1u);
            }
            break;
        default:      /* 3 → 移回原处 */
            g_inj.raw_dx = (int32_t)g_inj.raw_dx - g_inj.silent_dx;
            g_inj.raw_dy = (int32_t)g_inj.raw_dy - g_inj.silent_dy;
            g_inj.silent_dx = 0;
            g_inj.silent_dy = 0;
            g_inj.silent_phase = 0u;
            break;
        }
    }
}

/* ===================================================================== */
/* ★ 多键组合 / 原始整帧                                                  */
/* ===================================================================== */

void state_inj_key_multi(const uint8_t *keys, uint8_t n, uint8_t mod, uint8_t action, uint16_t hold_ms)
{
    uint8_t k;uint32_t irq;
    if (!keys || !n || action>2u) { return; }
    if (n>6u) { n=6u; }
    irq=crit_enter();
    if (action==2u) {
        memset(g_inj.multi_keys,0,6);memcpy(g_inj.multi_keys,keys,n);
        g_inj.multi_mod=mod;g_inj.multi_active=1;
        g_inj.multi_deadline=g_now_ms+(hold_ms?hold_ms:50u);
    } else {
        for(k=0;k<n;k++) { (void)state_inj_set_key(keys[k],(uint8_t)(action==0u)); }
        for(k=0;k<8;k++) if(mod&(1u<<k)) { (void)state_inj_set_key((uint8_t)(0xE0u+k),(uint8_t)(action==0u)); }
    }
    publish_injected_keyboard();crit_exit(irq);
}

void state_inj_raw_frame(uint8_t buttons, int16_t x, int16_t y, int8_t wheel,
                         int8_t pan, int8_t tilt)
{
    uint32_t c;

    c = crit_enter();
    /* 同上：保留固件自管的按键位 */
    state_inj_set_buttons(buttons);
    g_inj.raw_dx = (int32_t)g_inj.raw_dx + x;
    g_inj.raw_dy = (int32_t)g_inj.raw_dy + y;
    g_inj.acc_wheel = (int32_t)g_inj.acc_wheel + wheel;

    /* pan/tilt：只有当前生效的报表布局里有这两个字段才发得出去 */
    if (pan != 0 || tilt != 0)
    {
        g_inj.unrepresentable++;
    }
    crit_exit(c);
}

uint16_t state_inj_unrepresentable(void)
{
    uint16_t v;
    uint32_t c = crit_enter();
    v = g_inj.unrepresentable;
    crit_exit(c);
    return v;
}

void state_mask_set_axis_dir(uint8_t axis, uint8_t on)
{
    uint8_t bit;
    uint32_t c;

    /* 2..5 = X+/X-/Y+/Y-；6..7 = 滚轮 W+/W-（映射到 bit4/bit5） */
    if (axis < 2u || axis > 7u) { return; }
    bit = (uint8_t)(1u << (axis - 2u));

    c = crit_enter();
    if (on)
    {
        g_mask.axis_dir_mask = (uint8_t)(g_mask.axis_dir_mask | bit);
        /* 丢掉该方向已积压的真实位移（不清注入的：R1） */
        if ((bit & 0x01u) != 0u && g_real.acc_dx > 0) { g_real.acc_dx = 0; }
        if ((bit & 0x02u) != 0u && g_real.acc_dx < 0) { g_real.acc_dx = 0; }
        if ((bit & 0x04u) != 0u && g_real.acc_dy > 0) { g_real.acc_dy = 0; }
        if ((bit & 0x08u) != 0u && g_real.acc_dy < 0) { g_real.acc_dy = 0; }
        if ((bit & 0x10u) != 0u && g_real.acc_wheel > 0) { g_real.acc_wheel = 0; }
        if ((bit & 0x20u) != 0u && g_real.acc_wheel < 0) { g_real.acc_wheel = 0; }
    }
    else
    {
        g_mask.axis_dir_mask = (uint8_t)(g_mask.axis_dir_mask & (uint8_t)~bit);
    }
    crit_exit(c);
}

void state_mask_set_axis(uint8_t axis, uint8_t on)
{
    uint32_t c;
    uint8_t  bit;

    /* axis: 0 = X / 1 = Y / 2 = 滚轮（非法值直接忽略，不越界） */
    if (axis > 2u) { return; }
    bit = (uint8_t)(1u << axis);

    c = crit_enter();

    if (on)
    {
        g_mask.axis_mask = (uint8_t)(g_mask.axis_mask | bit);
    }
    else
    {
        g_mask.axis_mask = (uint8_t)(g_mask.axis_mask & (uint8_t)~bit);
    }

    /* ★★★ R2 的核心：屏蔽状态变化时，立刻清掉该轴在 real_* 里待发的积压位移。
     *
     * 场景：用户移动鼠标 200 像素，同时程序屏蔽了 X 轴。
     *   这 200 像素若留着，解除屏蔽的那一刻会以"一大步"补发出去，
     *   被控机上看就是鼠标瞬间跳 200 像素 —— 既是可见异常，
     *   也会污染 Apotheosis 的延迟标定与 Smith 扣账。
     * 两个方向都要清：
     *   · 开启屏蔽时清：屏蔽期间本就不该有该轴输出；
     *   · 解除屏蔽时清：屏蔽期间累积的历史位移不该补发。 */
    if (bit == 0x01u)      { g_real.acc_dx = 0; }
    else if (bit == 0x02u) { g_real.acc_dy = 0; }
    else                   { g_real.acc_wheel = 0; }
    crit_exit(c);
}

void state_mask_set_key(uint8_t hid_key, uint8_t on)
{
    uint8_t idx = (uint8_t)(hid_key >> 3);
    uint8_t bit = (uint8_t)(1u << (hid_key & 0x07u));
    uint32_t c = crit_enter();

    if (on)
    {
        g_mask.kbd_keymap[idx] |= bit;
    }
    else
    {
        g_mask.kbd_keymap[idx] = (uint8_t)(g_mask.kbd_keymap[idx] & (uint8_t)~bit);
    }
    crit_exit(c);
}

void state_mask_set_keyboard_all(uint16_t duration_ms)
{
    uint32_t c = crit_enter();

    if (duration_ms == 0u)
    {
        g_mask.kbd_all = 0u;
        g_mask.kbd_all_deadline = 0u;
        crit_exit(c);
        return;
    }
    if (duration_ms > KBD_MASK_MAX_MS) { duration_ms = KBD_MASK_MAX_MS; }

    g_mask.kbd_all = 1u;
    g_mask.kbd_all_deadline = g_now_ms + duration_ms;
    crit_exit(c);
}

void state_mask_clear_all(void)
{
    uint32_t c = crit_enter();
    g_mask.btn_mask = 0u;
    g_mask.axis_mask = 0u;
    g_mask.kbd_all = 0u;
    g_mask.kbd_all_deadline = 0u;
    memset(g_mask.kbd_keymap, 0, sizeof(g_mask.kbd_keymap));

    /* 同样按 R2 清积压 */
    g_real.acc_dx = 0;
    g_real.acc_dy = 0;
    crit_exit(c);
}

/* ============================ 运行配置 ============================ */

void state_set_pass_mode(uint8_t mode)
{
    uint32_t c;

    if (mode > PASS_OFF) { mode = PASS_OFF; }
    if (mode == g_cfg.pass_mode) { return; }

    c = crit_enter();

    /* ★ 切模式必须清掉被关闭那条路的积压，否则切换瞬间会喷一大步。
     * 同时释放被关闭那条路"透传出去的持续态"，避免切模式造成卡键。 */
    /* 持续的原始按钮/键盘状态必须保留供回读；输出合并会负责屏蔽和释放。 */
    if (mode == PASS_KBD_ONLY || mode == PASS_OFF)
    {
        g_real.acc_dx = 0;
        g_real.acc_dy = 0;
        g_real.acc_wheel = 0;
    }

    g_cfg.pass_mode = mode;
    crit_exit(c);
}

void state_set_rate(uint8_t rate)
{
    /* ★ 与 read-modify 的其它入口保持同一纪律：改共享配置一律进临界区。
     *   本函数既可能从主循环调（Flash 加载），也可能从串口中断调（命令）——
     *   两边都要原子，否则会与"另一边的同字段写"交错。 */
    uint32_t cs = crit_enter();
    if (rate > RATE_8K) { rate = RATE_8K; }
    g_cfg.rate = rate;
    crit_exit(cs);
}

void state_set_smooth(uint8_t on, uint8_t steps, uint8_t maxstep)
{
    uint32_t cs = crit_enter();
    if (steps < 1u) { steps = 1u; }
    if (steps > SMOOTH_STEPS_MAX) { steps = SMOOTH_STEPS_MAX; }
    if (maxstep == 0u) { maxstep = SMOOTH_MAXSTEP_DEFAULT; }
    g_cfg.smooth_on      = (on != 0u) ? 1u : 0u;
    g_cfg.smooth_steps   = steps;
    g_cfg.smooth_maxstep = maxstep;
    crit_exit(cs);
}

/* ============================ 1ms 节拍 ============================ */

void state_tick_1ms(void)
{
    uint32_t ownership_irq = crit_enter();
    uint8_t i, buttons_changed = 0u, keyboard_changed = 0u;
    g_now_ms++;
    tick_sched_turbo_silent();
    if (g_inj.multi_active && (int32_t)(g_now_ms-g_inj.multi_deadline)>=0) {
        g_inj.multi_active=0u; publish_injected_keyboard();
    }
    publish_injected_buttons();

    /* ---- a) CLICK 到期 → 弹起对应按键 ---- */
    for (i = 0u; i < 5u; i++)
    {
        uint8_t bit = (uint8_t)(1u << i);
        if ((s_click_active & bit) && (int32_t)(g_now_ms - s_click_deadline[i]) >= 0)
        { s_click_active &= (uint8_t)~bit; buttons_changed = 1u; }
    }
    if (buttons_changed) { publish_injected_buttons(); }

    /* ---- b) KEY_TAP 到期 → 弹起对应键 ---- */
    for (i = 0u; i < 6u; i++)
    {
        if (s_taps[i].active && (int32_t)(g_now_ms - s_taps[i].deadline) >= 0)
        { s_taps[i].active = 0u; keyboard_changed = 1u; }
    }
    if (keyboard_changed) { publish_injected_keyboard(); }

    /* ---- c) 注入键盘卡键保护 ----
     * 超过 kbd_hold_guard_ms 仍按着 → 强释放。
     * 这是"上位机崩了导致键卡死"的最后一道闸。 */
    if ((keys_any(g_inj.kbd_keys) || g_inj.kbd_mod != 0u) &&
        g_cfg.kbd_hold_guard_ms != 0u)
    {
        if (g_inj.kbd_deadline == 0u)
        {
            g_inj.kbd_deadline = g_now_ms;      /* 起算 */
        }
        else if ((uint32_t)(g_now_ms - g_inj.kbd_deadline) >= g_cfg.kbd_hold_guard_ms)
        {
            s_keyboard_abs_mod = 0u;
            memset(s_keyboard_abs_keys, 0, sizeof(s_keyboard_abs_keys));
            memset(s_taps, 0, sizeof(s_taps));
            g_inj.kbd_mod = 0u;
            memset(g_inj.kbd_keys, 0, sizeof(g_inj.kbd_keys));
            g_inj.tap_key = 0u;
            g_inj.tap_mod = 0u;
            g_inj.tap_active = 0u;
            g_inj.tap_deadline = 0u;
            g_inj.kbd_deadline = 0u;
        }
    }
    else
    {
        g_inj.kbd_deadline = 0u;
    }

    /* ---- d) 注入鼠标按键卡键保护（仅针对非 CLICK 的持续按住） ---- */
    if (s_button_abs != 0u && BTN_HOLD_GUARD_MS != 0u)
    {
        if (g_inj.btn_deadline == 0u)
        {
            g_inj.btn_deadline = g_now_ms;
        }
        else if ((uint32_t)(g_now_ms - g_inj.btn_deadline) >= BTN_HOLD_GUARD_MS)
        {
            s_button_abs = 0u;
            publish_injected_buttons();
            g_inj.btn_deadline = 0u;
        }
    }
    else if (s_button_abs == 0u)
    {
        g_inj.btn_deadline = 0u;
    }

    if (s_real_alive_seen && (uint32_t)(g_now_ms-s_real_alive_ms)>REAL_HOST_SILENCE_GUARD_MS) {
        memset(s_real_gamepad,0,20);s_real_gamepad[1]=20;
        g_real.btn_mask=0;g_real.kbd_mod=0;memset(g_real.kbd_keys,0,6);memset(g_real.kbd_bitmap,0,32);
        s_real_alive_seen=0;s_real_guard_trips++;
    }
    /* ---- e) 真实键盘整体屏蔽的时效解除 ----
     * ★ 架构契约：屏蔽到期必须【准时】解除，不受链路状况影响。
     *   定时器在固件里，不依赖上位机再发一条解除命令。 */
    if (g_mask.kbd_all != 0u &&
        (int32_t)(g_now_ms - g_mask.kbd_all_deadline) >= 0)
    {
        g_mask.kbd_all = 0u;
        g_mask.kbd_all_deadline = 0u;
    }
    crit_exit(ownership_irq);
}

/* ============================ 合并输出 ============================ */

/* Return excess to its original source, preserving cancellation and totals.
 * RAW has priority over smoothed injection; neither wraps at an 8-bit cast. */
static int16_t limit_axis(int32_t *real, int32_t *injected, int32_t *raw, int16_t limit)
{
    int32_t total = *real + *injected + *raw;
    int32_t excess = total > limit ? total - limit : (total < -limit ? total + limit : 0);
    int32_t *sources[3] = { real, injected, raw };
    uint8_t i;
    for (i = 0u; i < 3u && excess != 0; i++)
    {
        int32_t take = 0;
        if (excess > 0 && *sources[i] > 0) { take = *sources[i] < excess ? *sources[i] : excess; }
        if (excess < 0 && *sources[i] < 0) { take = *sources[i] > excess ? *sources[i] : excess; }
        *sources[i] -= take;
        excess -= take;
    }
    return (int16_t)(*real + *injected + *raw);
}

void state_take_output_limited(state_out_t *out, uint32_t now_ms, int16_t axis_limit)
{
    uint32_t ownership_irq = crit_enter();
    int32_t real_dx = 0, real_dy = 0, real_wh = 0;
    uint8_t pass_mouse;
    uint8_t pass_kbd;

    (void)now_ms;   /* 保留参数：平滑节拍未来可能用到微秒级时间戳 */

    pass_mouse = (g_cfg.pass_mode == PASS_BOTH ||
                  g_cfg.pass_mode == PASS_MOUSE_ONLY) ? 1u : 0u;
    pass_kbd   = (g_cfg.pass_mode == PASS_BOTH ||
                  g_cfg.pass_mode == PASS_KBD_ONLY) ? 1u : 0u;

    /* ---------- 1) 取真实位移并按轴屏蔽过滤（★ R2） ---------- */
    if (pass_mouse)
    {
        int32_t dx = g_real.acc_dx;
        int32_t dy = g_real.acc_dy;

        if (g_mask.axis_mask & 0x01u) { dx = 0; }   /* X 屏蔽 → 丢弃真实 X 分量 */
        if (g_mask.axis_mask & 0x02u) { dy = 0; }   /* Y 屏蔽 → 丢弃真实 Y 分量 */

        if ((g_mask.axis_dir_mask & 1u) && dx > 0) { dx = 0; g_real.acc_dx = 0; }
        if ((g_mask.axis_dir_mask & 2u) && dx < 0) { dx = 0; g_real.acc_dx = 0; }
        if ((g_mask.axis_dir_mask & 4u) && dy > 0) { dy = 0; g_real.acc_dy = 0; }
        if ((g_mask.axis_dir_mask & 8u) && dy < 0) { dy = 0; g_real.acc_dy = 0; }
        if ((g_mask.axis_mask & 4u) || ((g_mask.axis_dir_mask & 16u) && g_real.acc_wheel > 0) ||
            ((g_mask.axis_dir_mask & 32u) && g_real.acc_wheel < 0)) { g_real.acc_wheel = 0; }
        real_dx = dx;
        real_dy = dy;
        real_wh = g_real.acc_wheel;
    }

    /* 只有被屏蔽的输入丢弃。未发送完的位移留在原来源等待下一次 USB 提交。 */
    if (!pass_mouse || (g_mask.axis_mask & 1u)) { g_real.acc_dx = 0; }
    if (!pass_mouse || (g_mask.axis_mask & 2u)) { g_real.acc_dy = 0; }
    if (!pass_mouse) { g_real.acc_wheel = 0; }

    /* ---------- 2) 先弹出一个位移段进累积器（★ 逐段回放） ----------
     * MOVE_BATCH 的每一段在**各自的上报节拍**里被送出，
     * 而不是在一个节拍里被合并。这是 Apotheosis "保留中间轨迹"的要求。 */
    if (g_inj.seg_head != g_inj.seg_tail &&
        g_inj.queue_dx == 0 && g_inj.queue_dy == 0 && g_inj.raw_dx == 0 && g_inj.raw_dy == 0)
    {
        g_inj.queue_dx += g_inj.seg[g_inj.seg_tail].dx;
        g_inj.queue_dy += g_inj.seg[g_inj.seg_tail].dy;
        g_inj.seg_tail = (uint8_t)((g_inj.seg_tail + 1u) % INJ_SEG_MAX);
    }

    /* ---------- 3) 取注入位移（可选细分） ---------- */
    {
        int32_t idx = g_inj.queue_dx;
        int32_t idy = g_inj.queue_dy;
        int32_t iwh = g_inj.acc_wheel;
        int32_t raw_dx = g_inj.raw_dx, raw_dy = g_inj.raw_dy, zero = 0;

        if (g_cfg.smooth_on && g_cfg.smooth_steps > 1u)
        {
            int32_t ms = (int32_t)g_cfg.smooth_maxstep;
            if ((idx > ms) || (idx < -ms) || (idy > ms) || (idy < -ms))
            {
                int32_t sx = idx / (int32_t)g_cfg.smooth_steps;
                int32_t sy = idy / (int32_t)g_cfg.smooth_steps;

                if (sx == 0 && idx != 0) { sx = (idx > 0) ? 1 : -1; }
                if (sy == 0 && idy != 0) { sy = (idy > 0) ? 1 : -1; }
                idx = sx;
                idy = sy;
            }
        }
        /* else：直达模式，全部取走 —— 对应 Apotheosis 的 directSend 语义 */

        /* ---------- 4) 合并位移 = 真实(已过滤) + 注入 ---------- */
        out->dx = limit_axis(&real_dx, &idx, &raw_dx, axis_limit);
        out->dy = limit_axis(&real_dy, &idy, &raw_dy, axis_limit);
        out->wheel = (int8_t)limit_axis(&real_wh, &iwh, &zero, 127);
        out->real_dx = real_dx; out->real_dy = real_dy;
        out->inj_dx = idx; out->inj_dy = idy;
        out->raw_dx = raw_dx; out->raw_dy = raw_dy;
        out->real_wheel = (int16_t)real_wh; out->inj_wheel = (int16_t)iwh;
        g_real.acc_dx -= real_dx; g_real.acc_dy -= real_dy; g_real.acc_wheel -= real_wh;
        g_inj.queue_dx -= idx; g_inj.queue_dy -= idy;
        g_inj.raw_dx -= raw_dx; g_inj.raw_dy -= raw_dy;
        g_inj.acc_wheel -= iwh;
    }

    /* ---------- 5) 鼠标按键合并（★ R1：屏蔽只挡真实） ---------- */
    {
        uint8_t real_btn = pass_mouse ? g_real.btn_mask : 0u;

        real_btn = (uint8_t)(real_btn & (uint8_t)~g_mask.btn_mask);   /* ★ 只过滤真实 */
        out->btn_mask = (uint8_t)((real_btn | g_inj.btn_mask) & 0x1Fu);
        /* 注入按键永不被屏蔽（R1） */
    }

    state_peek_keyboard(out);

    /* ---------- 7) 变化检测 ----------
     * 鼠标报表：每个上报周期都发。这是标准鼠标行为（无位移时发 0 报表），
     *           也让上位机的"移动发出时刻"有明确节拍可对齐。
     * 键盘报表：仅在有变化时发，避免刷屏占用中断端点。 */
    out->has_mouse = 1u;

    out->has_keyboard = 0u;
    if (out->kbd_mod != g_real.last_kbd_mod ||
        !keys_equal(out->kbd_keys, g_real.last_kbd_keys) ||
        memcmp(out->kbd_bitmap, g_real.last_kbd_bitmap, 32u) != 0)
    {
        out->has_keyboard = 1u;
        g_real.last_kbd_mod = out->kbd_mod;
        keys_copy(g_real.last_kbd_keys, out->kbd_keys);
        memcpy(g_real.last_kbd_bitmap, out->kbd_bitmap, 32u);
    }
    crit_exit(ownership_irq);
}

void state_take_output(state_out_t *out, uint32_t now_ms)
{
    state_take_output_limited(out, now_ms, 32767);
}

void state_take_injected_output(state_out_t *out,uint32_t now)
{
    uint8_t i;
    uint32_t cs=crit_enter();int32_t x,y;
    state_take_output(out,now);x=out->inj_dx+out->raw_dx;y=out->inj_dy+out->raw_dy;
    out->dx=(int16_t)(x>32767?32767:x<-32767?-32767:x);out->dy=(int16_t)(y>32767?32767:y<-32767?-32767:y);
    out->wheel=(int8_t)out->inj_wheel;out->btn_mask=g_inj.btn_mask;out->kbd_mod=g_inj.kbd_mod;memcpy(out->kbd_keys,g_inj.kbd_keys,6);
    memset(out->kbd_bitmap,0,32);out->kbd_bitmap[0xE0u>>3]=g_inj.kbd_mod;
    for(i=0;i<6u;i++)if(g_inj.kbd_keys[i])out->kbd_bitmap[g_inj.kbd_keys[i]>>3]|=(uint8_t)(1u<<(g_inj.kbd_keys[i]&7u));
    out->real_dx=out->real_dy=out->real_wheel=0;crit_exit(cs);
}

void state_restore_mouse_output(const state_out_t *out)
{
    uint32_t ownership_irq = crit_enter();
    g_real.acc_dx += out->real_dx; g_real.acc_dy += out->real_dy;
    g_real.acc_wheel += out->real_wheel;
    g_inj.queue_dx += out->inj_dx; g_inj.queue_dy += out->inj_dy;
    g_inj.raw_dx += out->raw_dx; g_inj.raw_dy += out->raw_dy;
    g_inj.acc_wheel += out->inj_wheel;
    crit_exit(ownership_irq);
}

/* Observe desired keyboard state without consuming movement or acknowledging
 * a USB submission. EP1 retries are independent of the mouse endpoint. */
void state_peek_keyboard(state_out_t *out)
{
    uint8_t i, n = 0u;
    uint16_t code;
    out->kbd_mod = 0u;
    memset(out->kbd_keys, 0, 6u);
    memset(out->kbd_bitmap, 0, 32u);
    if ((g_cfg.pass_mode == PASS_BOTH || g_cfg.pass_mode == PASS_KBD_ONLY) && !g_mask.kbd_all)
    {
        out->kbd_mod = (uint8_t)(g_real.kbd_mod & (uint8_t)~g_mask.kbd_keymap[0xE0u >> 3]);
        for (i = 0u; i < 32u; i++)
        {
            out->kbd_bitmap[i] = (uint8_t)(g_real.kbd_bitmap[i] & (uint8_t)~g_mask.kbd_keymap[i]);
        }
        for (i = 0u; i < 6u; i++)
        {
            uint8_t k = g_real.kbd_keys[i];
            if (k && !(g_mask.kbd_keymap[k >> 3] & (1u << (k & 7u))))
            {
                out->kbd_keys[n++] = k;
                out->kbd_bitmap[k >> 3] |= (uint8_t)(1u << (k & 7u));
            }
        }
        for (code = 4u; code <= 255u && n < 6u; code++)
        {
            uint8_t j;
            if (code >= 0xE0u && code <= 0xE7u) { continue; }
            if (!(out->kbd_bitmap[code >> 3] & (1u << (code & 7u)))) { continue; }
            for (j = 0u; j < n && out->kbd_keys[j] != (uint8_t)code; j++) { }
            if (j == n) { out->kbd_keys[n++] = (uint8_t)code; }
        }
    }
    keys_merge(out->kbd_keys, g_inj.kbd_keys);
    out->kbd_mod |= g_inj.kbd_mod;
    out->kbd_bitmap[0xE0u >> 3] = out->kbd_mod;
    for (i = 0u; i < 6u; i++)
    {
        uint8_t k = g_inj.kbd_keys[i];
        if (k != 0u) { out->kbd_bitmap[k >> 3] |= (uint8_t)(1u << (k & 7u)); }
    }
}

/* ============================ 上报给上位机 ============================ */

uint8_t state_real_button_report(void)
{
    /* ★ R3：返回【未过滤】的真实按键位。
     * 上位机的热键判定要看到"人手实际按了什么"，
     * 即使这个按键正被屏蔽、没有透传给被控机。 */
    return (uint8_t)(g_real.btn_mask & 0x1Fu);
}

uint8_t state_inj_button_report(void)
{
    return (uint8_t)(g_inj.btn_mask & 0x1Fu);
}

uint8_t state_real_kbd_mod(void)
{
    return g_real.kbd_mod;
}

const uint8_t *state_real_kbd_keys(void)
{
    return g_real.kbd_keys;
}

uint8_t state_inj_drop_events(void)
{
    return (g_inj.drop_events > 255u) ? 255u : (uint8_t)g_inj.drop_events;
}

void state_inj_note_cmd(void)
{
    uint32_t c = crit_enter();

    if (g_inj.btn_mask != 0u)
    {
        g_inj.btn_deadline = (g_now_ms != 0u) ? g_now_ms : 1u;
    }
    if (keys_any(g_inj.kbd_keys) || g_inj.kbd_mod != 0u)
    {
        g_inj.kbd_deadline = (g_now_ms != 0u) ? g_now_ms : 1u;
    }

    crit_exit(c);
}
