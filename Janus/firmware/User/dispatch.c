/**
 * @file    dispatch.c
 * @brief   命令分发实现
 *
 * 设计要点（对齐 Apotheosis 架构）：
 *
 *   1. ACK-free 默认。
 *      数据帧里 SEQ 的 bit7 是"请求应答位"。上位机默认不置位 —— 于是固件
 *      收到即执行、不产生任何反向流量。这是 Apotheosis 的
 *      "上位机必须 ACK-free：写完即视为成功，不要等待应答" 在设备侧的对应实现。
 *
 *   2. 位移命令不做任何"攒批"，到达即入注入队列，由 HID 输出节拍取走。
 *      这样"移动发出的时刻"由固定的上报周期决定，可预测、可标定。
 *
 *   3. 断连保护只停注入，不停透传。
 *      上位机崩溃/断线时，用户的真实鼠标键盘必须继续能用 —— 这是架构要求。
 *
 *   4. 所有屏蔽命令走 state_mask_*，由 state.c 统一保证"只挡真实 + 清积压"。
 */

#include "dispatch.h"
#include "state.h"
#include "crit.h"
#include "safety.h"
#include "dev_hid.h"
#include "link.h"
#include "irq_guard.h"
#include "runtime_perf.h"
#include "hid_diag.h"
#include "network_config.h"
#include <string.h>

/* ============================ 统计 ============================ */

typedef struct
{
    uint32_t rx_frames[3];
    uint32_t crc_err;
    uint32_t cmd_bad;
    uint32_t tx_frames;
} dispatch_stats_t;

static dispatch_stats_t s_st;

#define REJECT_RINGSZ   8u

typedef struct
{
    uint8_t cmd;
    uint8_t reason;
    uint8_t seq;
    uint8_t pad;
} reject_rec_t;

static reject_rec_t s_reject[REJECT_RINGSZ];
static uint8_t      s_reject_head;
static uint8_t      s_reject_n;

/** 记一条"命令被拒/被忽略"。为什么需要：卡键、屏蔽没生效这类问题的第一手线索就是它。 */
static void note_reject(uint8_t cmd, uint8_t reason, uint8_t seq)
{
    uint32_t c = crit_enter();
    s_reject[s_reject_head].cmd    = cmd;
    s_reject[s_reject_head].reason = reason;
    s_reject[s_reject_head].seq    = (uint8_t)(seq & PROTO_SEQ_MASK);
    s_reject[s_reject_head].pad    = 0u;
    s_reject_head = (uint8_t)((s_reject_head + 1u) % REJECT_RINGSZ);
    if (s_reject_n < REJECT_RINGSZ) { s_reject_n++; }
    crit_exit(c);
}

/** 返回记录条数；按**时间顺序**（旧 → 新）拷进 out */
static uint8_t take_rejects(reject_rec_t *out, uint8_t cap)
{
    uint8_t i, n;
    uint32_t c = crit_enter();

    n = s_reject_n;
    if (n > cap) { n = cap; }
    for (i = 0u; i < n; i++)
    {
        const uint8_t idx = (uint8_t)((s_reject_head + REJECT_RINGSZ - n + i) % REJECT_RINGSZ);
        out[i] = s_reject[idx];
    }
    crit_exit(c);
    return n;
}

/** 运行参数（与 state 内的一致；这里只保存需要持久化的部分） */
/* ★★ 断连保护的超时值**只认 g_cfg.inject_timeout_ms**（2026-10-15 二轮审计）。
 *
 *   原来 dispatch 自己还有一份 s_inject_timeout_ms：CMD_SET_TIMEOUT 只改这一份，
 *   而 Flash 加载（cfg_store_apply）只改 g_cfg 那一份 —— 于是：
 *     · 掉电重启后，**存下来的超时值被忽略**，闸门回到编译期默认值；
 *     · "保存到板子"存的是 `g_cfg` 里那个**旧的**值（用户刚设的值存不进去）；
 *     · 诊断回读（dispatch_inject_timeout）报的是本地那份 → 上位机看到的值
 *       与实际生效的值也能不一致。
 *   两份存储 = 三条静默不一致路径，所以合并成一份。 */
/* 仅作诊断标志（由节拍维护）：1 = 命令通道活跃。
 * ★ 它**不再**用来拒绝命令 —— 见 handle_frame 开头的说明。 */
static uint8_t  s_inject_allowed    = 1u;
static uint32_t s_last_cmd_ms       = 0u;
static uint8_t  s_seq_tx            = 0u;

/* ---- 被推迟到主循环执行的重活（中断里只置标志：见 dispatch.h 的说明） ----
 *
 * ★★ s_defer 是"中断置位、主循环清位"的**读—改—写**共享变量：
 *   UART 中断里 `s_defer |= bit`，主循环里 `s_defer &= ~bit`。
 *   两者之间只要插一下，刚置的位就会被主循环的写回抹掉 ——
 *   表现是"改了上报率/发了存配置命令，却什么都没发生"，而且无声无息。
 *   所以两处都必须在 crit 临界区里做（见 crit.h）。 */
#define DEFER_RATE      0x01u
#define DEFER_IDENTITY  0x02u
#define DEFER_SAVE      0x04u
#define DEFER_RESET     0x08u
#define DEFER_NET       0x10u
#define DEFER_BAUD      0x20u
#define DEFER_MODE      0x40u   /* 工作模式变了：要重建克隆 + 换输出节奏 + 重连 */

static volatile uint8_t  s_defer;
static volatile uint8_t  s_defer_rate;
static volatile uint16_t s_defer_vid;
static volatile uint16_t s_defer_pid;

/** 置一个"待办重活"位（可在中断里调用） */
static void defer_set(uint8_t bit)
{
    uint32_t c = crit_enter();
    s_defer = (uint8_t)(s_defer | bit);
    crit_exit(c);
}

/** 取走全部待办位（只允许主循环调用） */
static uint8_t defer_take(void)
{
    uint32_t c = crit_enter();
    uint8_t  v = s_defer;
    s_defer = 0u;
    crit_exit(c);
    return v;
}

/* ---- 待补发的异步事件（中断里只入队，主循环 link_broadcast） ---- */
/* ★★ 队列深度从 4 提到 16（2026-10-15 二轮审计）：
 *   事件是"变化才产生"的，但一次插拔就可能连着产生好几条
 *   （EVT_HOST_DEV / EVT_USB_ENUM / EVT_CLONE_STATE / EVT_FAULT…），
 *   而队列**每轮主循环才排空一次** —— 深度 4 时一次突发就可能把
 *   最后那条（往往是最重要的故障/克隆结果）**静默丢掉**。
 *   16 条只占 32 字节，代价可忽略。
 *   纵深防御：EVT_FAULT 的内容在 CMD_GET_STATS 里也有（fault_code），
 *   所以即使极端情况下丢了事件，上位机仍能读到真相。 */
#define ASYNC_Q_MAX     16u
static volatile uint16_t s_async_q_drop;      /* 队列满被丢的事件数（诊断） */
static volatile uint8_t s_async_q_evt[ASYNC_Q_MAX];
static volatile uint8_t s_async_q_arg[ASYNC_Q_MAX];
static volatile uint8_t s_async_q_head;
static volatile uint8_t s_async_q_tail;
static volatile uint8_t s_async_btn_pending;
static volatile uint8_t s_async_key_pending;
static uint8_t s_gamepad_raw_previous[4],s_gamepad_raw_valid;
static uint8_t s_gamepad_layout_previous=255;

/* 被推迟的链路重配（同样不能在中断里做：ETH_LibInit / USART_Init 都是重活，
 * 而且在"正在收帧的那个 USART 自己的中断里"改它自己的波特率更危险） */
static volatile uint8_t  s_defer_ip[4];
static volatile uint8_t  s_defer_gw[4];
static volatile uint8_t  s_defer_mask[4];
static volatile uint16_t s_defer_port;
static volatile uint32_t s_defer_baud;
static uint32_t s_defer_baud_at;
static uint8_t s_defer_baud_link;
static uint16_t s_defer_baud_guard, s_defer_baud_token;
static struct {
    uint32_t previous, started, confirmed_baud;
    uint16_t timeout, token, confirmed_token;
    uint8_t active, link, confirmed_link;
} s_baud_trial;
#define BAUD_ACK_DRAIN_MS 250u

/* 外部依赖 */
void link_log(const char *fmt, ...);
void link_serial_set_baud(uint32_t baud);
void link_eth_reconfigure(const uint8_t ip[4], const uint8_t gw[4],
                          const uint8_t mask[4], uint16_t port);
void link_eth_get_config(uint8_t ip[4], uint8_t gw[4], uint8_t mask[4], uint16_t *port);
void link_eth_set_port_probe(void);
void dev_hid_set_rate(uint8_t rate);
uint16_t dev_hid_interval_of(uint8_t rate);
void cfg_store_save(void);
void cfg_store_reset(void);
void cfg_store_apply(void);
uint32_t state_now_ms(void);
void host_hid_get_identity(uint16_t *vid, uint16_t *pid);
void dev_hid_soft_reconnect(void);
uint8_t dev_hid_clone_active(void);

/* ============================ 应答 ============================ */

static void send_resp(link_t *l, uint8_t cmd, uint8_t seq, const uint8_t *p, uint8_t n)
{
    if (link_send_frame(l, cmd, seq, 0u, p, n))
    {
        s_st.tx_frames++;
    }
}

static void send_ack(link_t *l, uint8_t seq)
{
    uint8_t p = (uint8_t)(seq & PROTO_SEQ_MASK);
    send_resp(l, RESP_ACK, seq, &p, 1u);
}

static void send_nak(link_t *l, uint8_t seq, uint8_t reason)
{
    uint8_t p[2];
    p[0] = (uint8_t)(seq & PROTO_SEQ_MASK);
    p[1] = reason;
    send_resp(l, RESP_NAK, seq, p, 2u);
}

/* ============================ 各命令 ============================ */

/* --- 位移 --- */

static void cmd_move(const proto_frame_t *f, uint8_t raw)
{
    if (f->len < 4u) { return; }
    if (raw)
    {
        state_inj_add_move_raw(proto_get_i16(&f->payload[0]),
                               proto_get_i16(&f->payload[2]));
    }
    else
    {
        state_inj_add_move(proto_get_i16(&f->payload[0]),
                           proto_get_i16(&f->payload[2]));
    }
}

static void cmd_move_batch(const proto_frame_t *f)
{
    /* ★ 逐段入队，而不是求和成一个总位移。
     *   求和会让中间轨迹丢失，影响 Apotheosis 的落点复现。 */
    uint8_t n, i;
    if (f->len < 1u) { return; }
    n = f->payload[0];
    if ((uint16_t)(1u + (uint16_t)n * 4u) > f->len) { return; }

    for (i = 0; i < n; i++)
    {
        /* ★ 用 add_segment 而不是 add_move：
         *   段进小队列，每个 HID 节拍只弹一段，从而真正"逐段回放"。 */
        state_inj_add_segment(proto_get_i16(&f->payload[1u + (uint16_t)i * 4u]),
                              proto_get_i16(&f->payload[3u + (uint16_t)i * 4u]));
    }
}

/* --- 鼠标按键 --- */

static void cmd_button_abs(const proto_frame_t *f)
{
    if (f->len < 1u) { return; }
    state_inj_set_buttons(f->payload[0]);
}

static void cmd_button_single(const proto_frame_t *f)
{
    if (f->len < 2u || f->payload[0] == 0u || f->payload[0] > 5u) { return; }
    state_inj_set_button((uint8_t)(1u << (f->payload[0] - 1u)), f->payload[1]);
}

static void cmd_click(const proto_frame_t *f)
{
    if (f->len < 3u) { return; }
    if (f->payload[0] == 0u || f->payload[0] > 5u) { return; }
    state_inj_click((uint8_t)(1u << (f->payload[0] - 1u)),
                    proto_get_u16(&f->payload[1]));
}

/* --- 滚轮 --- */

static void cmd_wheel(const proto_frame_t *f)
{
    if (f->len < 1u) { return; }
    state_inj_add_wheel((int8_t)f->payload[0]);
}

/* --- 键盘 --- */

static void cmd_key_abs(const proto_frame_t *f)
{
    if (f->len < 7u) { return; }
    state_inj_set_keyboard(f->payload[0], &f->payload[1]);
}

static uint8_t cmd_key_tap(const proto_frame_t *f)
{
    if (f->len < 4u) { return 0u; }
    return state_inj_tap(f->payload[0], f->payload[1], proto_get_u16(&f->payload[2]));
}

static uint8_t cmd_key_single(const proto_frame_t *f)
{
    if (f->len < 2u) { return 0u; }
    return state_inj_set_key(f->payload[0], f->payload[1]);
}

/* --- 屏蔽（★ 只作用于真实输入） --- */

static void cmd_mask_button(const proto_frame_t *f)
{
    if (f->len < 2u) { return; }
    if (f->payload[0] == 0u || f->payload[0] > 5u) { return; }
    state_mask_set_button(f->payload[0], f->payload[1]);
}

static void cmd_mask_key(const proto_frame_t *f)
{
    if (f->len < 2u) { return; }
    state_mask_set_key(f->payload[0], f->payload[1]);
}

static void cmd_mask_axis(const proto_frame_t *f)
{
    uint8_t axis, on;

    if (f->len < 2u) { note_reject(CMD_MASK_AXIS, 3u, f->seq); return; }

    axis = f->payload[0];
    on   = (uint8_t)(f->payload[1] ? 1u : 0u);

    /* ★★ 轴向取值**必须是向后兼容的**（2026-10-15 三轮审计）：
     *     0 = X 整轴 / 1 = Y 整轴          （最初发布就是这两条）
     *     2 = X+ / 3 = X- / 4 = Y+ / 5 = Y-（最初发布就是这四个方向）
     *     8 = 滚轮整轴 / 9 = W+ / 10 = W-  （本轮新增，**只用没被占用的号**）
     *   我一度把"滚轮整轴"塞进 2、方向整体后移一位 —— 那样**旧版上位机**
     *   发 axis=2（本意"s 屏蔽 X+") 会被新固件当成"屏蔽整个滚轮"，
     *   静默改变行为且毫无提示。新增能力应当**追加编号**，而不是重排既有编号。
     *   上位机侧同名常量在 janus_proto.h 的 MaskAxis，两边必须一致。 */
    if (axis <= 1u)
    {
        state_mask_set_axis(axis, on);                       /* 0/1 整轴 */
    }
    else if (axis <= 5u)
    {
        state_mask_set_axis_dir(axis, on);                   /* 2..5 方向（不变） */
    }
    else if (axis == 8u)
    {
        state_mask_set_axis(2u, on);                         /* 滚轮整轴 */
    }
    else if (axis == 9u || axis == 10u)
    {
        state_mask_set_axis_dir((uint8_t)(axis - 3u), on);   /* 9/10 → 方向 6/7 */
    }
    else
    {
        note_reject(CMD_MASK_AXIS, 4u, f->seq);
    }
}

static void cmd_mask_kbd_time(const proto_frame_t *f)
{
    if (f->len < 2u) { return; }
    state_mask_set_keyboard_all(proto_get_u16(&f->payload[0]));
}

/* --- 配置 --- */

static void cmd_set_passmode(const proto_frame_t *f)
{
    if (f->len < 1u) { return; }
    state_set_pass_mode(f->payload[0]);
    /* 曾经复用 EVT_STALL_MASK 报"模式已切换"，与 proto.h 里
     * "屏蔽生效中" 的语义不符（2026-10-15 修正）。上位机对未知事件
     * 本来就只计数，改动不影响兼容性。
     * ★ 同样不能在中断里广播 → 走请求。 */
    dispatch_request_async_event(EVT_PASS_MODE, g_cfg.pass_mode);
}

static void cmd_set_rate(const proto_frame_t *f)
{
    if (f->len < 1u) { return; }
    state_set_rate(f->payload[0]);
    /* ★ 推迟到主循环：dev_hid_set_rate() 会重配 TIM5 并且**软重连 USB 设备口**
     *   （里面是约 20ms 的忙等），在中断里跑会把 8K 上报节拍整段停掉。 */
    s_defer_rate = f->payload[0];
    defer_set(DEFER_RATE);
}

static void cmd_set_smooth(const proto_frame_t *f)
{
    if (f->len < 2u) { return; }
    state_set_smooth(f->payload[0], f->payload[1],
                     (f->len >= 3u) ? f->payload[2] : 0u);

    /* ★ 透传模式下的"轨迹细分"贵得多，必须让用户看得见：
     *   细分是把一个大位移摊到 N 个输出节拍上，代价 = (N-1) × 节拍间隔。
     *   性能模式节拍 125µs（4 步 ≈ 0.4ms，基本无感）；
     *   透传模式节拍跟随真设备（常见 1ms）→ 4 步 ≈ 3ms，**差 8 倍**。
     *   这不是 bug，是两种模式的固有代价 —— 但不能让它在暗处发生。 */
    /* ★ 这里的提示同样交给主循环（report_config_changes）——本函数在中断里。 */
}

static void cmd_set_net(const proto_frame_t *f)
{
    uint8_t  ip[4], gw[4], mask[4];
    uint16_t port;

    if (f->len < 14u) { return; }

    memcpy(ip,   &f->payload[0], 4);
    memcpy(gw,   &f->payload[4], 4);
    memcpy(mask, &f->payload[8], 4);
    port = proto_get_u16(&f->payload[12]);

    /* ★ 推迟到主循环：link_eth_reconfigure() 会重新初始化 WCHNET 协议栈并重建
     *   socket。在中断里做既会长时间停掉 8K 节拍，也和主循环的 WCHNET 调用冲突
     *   （库不可重入）。 */
    memcpy((void *)s_defer_ip,   ip,   4);
    memcpy((void *)s_defer_gw,   gw,   4);
    memcpy((void *)s_defer_mask, mask, 4);
    s_defer_port = port;
    defer_set(DEFER_NET);
}

static void cmd_get_version(link_t *l, const proto_frame_t *f)
{
    /* payload 11 字节，布局见 proto.h 的 RESP_VERSION_LEN 说明。
     * ★ caps 是 u32 且与 Apotheosis 的 mouse_driver::Capability 逐位一致 ——
     *   上位机驱动可以直接把它交给 IDriver::capabilities()，无需映射。 */
    uint8_t  p[RESP_VERSION_LEN + RESP_SEQ_ECHO_LEN];
    uint16_t vid = DEF_USB_VID, pid = DEF_USB_PID;

    dev_hid_get_identity(&vid, &pid);

    proto_put_u16(&p[0],  FW_VERSION);
    proto_put_u16(&p[2],  vid);
    proto_put_u16(&p[4],  pid);
    proto_put_u32(&p[6],  FW_CAPABILITIES);
    p[10] = g_cfg.pass_mode;
    /* ★ 末尾回显请求序号（见 proto.h 的说明）：让上位机能拒绝"迟到的同类响应" */
    p[RESP_VERSION_LEN] = (uint8_t)(f->seq & PROTO_SEQ_MASK);

    send_resp(l, RESP_VERSION, f->seq, p, RESP_VERSION_LEN + RESP_SEQ_ECHO_LEN);
}

static void cmd_get_network(link_t *l, const proto_frame_t *f)
{
    uint8_t p[17];uint16_t port;
    p[0]=1u; /* schema */
    link_eth_get_config(&p[1],&p[5],&p[9],&port);
    proto_put_u16(&p[13],port);
    p[15]=(uint8_t)((g_link_eth.up ? 1u : 0u) | (link_eth_is_linked() ? 2u : 0u));
    p[16]=(uint8_t)(f->seq&PROTO_SEQ_MASK);
    send_resp(l,RESP_NETWORK,f->seq,p,sizeof(p));
}

/** ★ 工作模式：只置状态；重建克隆 + 软重连交给主循环的延迟重活 */
static void cmd_set_mode(const proto_frame_t *f)
{
    uint8_t mode;

    if (f->len < 1u) { return; }
    mode = f->payload[0];
    if (mode == dev_hid_get_mode()) { return; }

    dev_hid_set_mode(mode);
    if(mode==MODE_GAMEPAD)dev_hid_clear_clone();

    /* ★ 改模式会改描述符（端点/间隔/序列号/键盘接口）→ 必须重建克隆并重新枚举。
     *   这两件事都不能在中断里做：
     *     · 重建克隆要遍历描述符、解析报表、写日志；
     *     · 软重连是 20ms 忙等。
     *   所以走和其它重活一样的延迟通道（DEFER_IDENTITY 那条路）。 */
    defer_set(DEFER_MODE);
    /* ★ 日志**不在这里打**：本函数在串口中断里，link_log 会走 vsnprintf。
     *   实际日志由主循环的 report_config_changes() 观测到变化后打。 */
}

/** 能力协商：上位机据此判断这台板子支持哪些命令/响应格式 */
/* ===================================================================== */
/* ★ 被拒命令的诊断记录（对齐参考实现"报告里记下最后被拒绝的命令"）        */
/* ===================================================================== */
static void cmd_get_rejects(link_t *l, const proto_frame_t *f)
{
    reject_rec_t rec[REJECT_RINGSZ];
    uint8_t      buf[1u + (REJECT_RINGSZ * 4u) + RESP_SEQ_ECHO_LEN];
    uint8_t      n = take_rejects(rec, REJECT_RINGSZ);
    uint8_t      i, k = 0u;

    buf[k++] = n;
    for (i = 0u; i < n; i++)
    {
        buf[k++] = rec[i].cmd;
        buf[k++] = rec[i].reason;
        buf[k++] = rec[i].seq;
        buf[k++] = rec[i].pad;
    }
    buf[k++] = (uint8_t)(f->seq & PROTO_SEQ_MASK);

    send_resp(l, RESP_REJECTS, f->seq, buf, k);
}

/**
 * @brief 配置变化观测（主循环）：把"中断里不能打的日志"搬到这里
 *
 * ★★ 为什么必须有（2026-10-15 二轮审计，成规模的一类问题）：
 *   `handle_frame()` 是在**串口中断**里跑的，而它调用的几个命令处理器
 *   （set_mode / set_smooth / set_timeout / kbd_hold）原来都直接 `link_log()` ——
 *   也就是在**中断里**跑 `vsnprintf`（十几微秒、吃栈、遍历可变参数）。
 *   本工程没有中断嵌套：这几十微秒会**整段推迟 8K 上报节拍**，
 *   而 dispatch.c 自己上面就写着"写日志不能放在中断里"（注释与代码打架）。
 *
 *   现在改成"状态观测"：主循环每轮比一次配置快照，变化时才打日志。
 *   好处不只是省中断时间 —— 无论变化来自命令、Flash 加载还是别的路径，都一定会被记到。
 */
static void report_config_changes(void)
{
    static uint8_t  last_mode = 0xFFu;
    static uint8_t  last_smooth = 0xFFu;
    static uint16_t last_timeout = 0xFFFFu;
    static uint16_t last_kbdhold = 0xFFFFu;

    const uint8_t  mode     = dev_hid_get_mode();
    const uint8_t  smooth   = (uint8_t)((g_cfg.smooth_on != 0u) ? 1u : 0u);
    const uint16_t timeout  = g_cfg.inject_timeout_ms;
    const uint16_t kbdhold  = g_cfg.kbd_hold_guard_ms;

    if (last_mode == 0xFFu)
    {
        /* 首轮只建立快照（上电开机不该刷一串日志） */
        last_mode = mode; last_smooth = smooth;
        last_timeout = timeout; last_kbdhold = kbdhold;
        return;
    }

    if (mode != last_mode)
    {
        last_mode = mode;
        link_log("cmd: 工作模式 → %s", mode==MODE_GAMEPAD?"gamepad":(mode == MODE_PASSTHROUGH) ? "透传" : "性能");
    }
    if (smooth != last_smooth)
    {
        last_smooth = smooth;
        if (smooth != 0u && mode == MODE_PASSTHROUGH)
        {
            /* 透传模式节拍跟随真设备：同样的步数贵 8 倍（1ms vs 125µs） */
            link_log("注意：透传模式下开启轨迹细分，每次位移会多等若干毫秒"
                     "（性能模式只有几百微秒）");
        }
        else
        {
            link_log("cmd: 轨迹细分 %s", (smooth != 0u) ? "开" : "关");
        }
    }
    if (timeout != last_timeout)
    {
        last_timeout = timeout;
        if (timeout == 0u) { link_log("cmd: 断连保护已关闭（timeout=0）"); }
    }
    if (kbdhold != last_kbdhold)
    {
        last_kbdhold = kbdhold;
        if (kbdhold == 0u) { link_log("cmd: 注入键盘卡键保护已关闭（kbd_hold=0）"); }
    }
}

/** 异步事件队列溢出 / 链路发送丢帧：有变化就打一条日志（主循环，按变化不刷屏） */
static void report_drops(void)
{
    static uint16_t last_evt_drop;
    static uint32_t last_tx_drop;
    const uint16_t evt_drop = s_async_q_drop;
    uint32_t tx_drop = 0u;
    uint8_t  i;

    if (evt_drop != last_evt_drop)
    {
        last_evt_drop = evt_drop;
        link_log("warn: 异步事件队列满，已丢 %u 条事件", (unsigned)evt_drop);
    }

    for (i = 0u; i < LINK_MAX; i++) { tx_drop += g_link[i].tx_drop; }
    if (tx_drop != last_tx_drop)
    {
        last_tx_drop = tx_drop;
        link_log("warn: 链路发送失败累计 %u 帧（对端未知/链路未就绪）", (unsigned)tx_drop);
    }
}

/** pan/tilt 无法表达时的"记一次"（主循环里按变化打日志，不刷屏） */
static uint16_t s_unrep_logged;

static void report_unrepresentable(void)
{
    const uint16_t v = state_inj_unrepresentable();
    if (v != s_unrep_logged)
    {
        s_unrep_logged = v;
        link_log("raw frame: pan/tilt 当前报表布局表达不了，已忽略 %u 次", (unsigned)v);
    }
}

/** 三态按键来源：5 个按键各回 0/1/2/3（没按/真实/注入/两者） */
static void cmd_get_button_src(link_t *l, const proto_frame_t *f)
{
    uint8_t buf[5u + RESP_SEQ_ECHO_LEN];
    uint8_t i;

    for (i = 0u; i < 5u; i++) { buf[i] = state_button_source((uint8_t)(i + 1u)); }
    buf[5] = (uint8_t)(f->seq & PROTO_SEQ_MASK);

    send_resp(l, RESP_BUTTON_SRC, f->seq, buf, 6u);
}

/** 单个 HID 键的三态来源（排查"这个键到底是谁按的"） */
static void cmd_query_key(link_t *l, const proto_frame_t *f)
{
    uint8_t buf[2];

    if (f->len < 1u) { note_reject(CMD_QUERY_KEY, 3u, f->seq); return; }

    buf[0] = state_key_source(f->payload[0]);
    buf[1] = (uint8_t)(f->seq & PROTO_SEQ_MASK);
    send_resp(l, RESP_KEY_STATE, f->seq, buf, 2u);
}

/** 连点调度：count 次点击，每次按住 hold_ms、间隔 gap_ms */
static void cmd_click_sched(const proto_frame_t *f)
{
    uint8_t  btn, count;
    uint16_t hold, gap;

    if (f->len < 6u) { note_reject(CMD_CLICK_SCHED, 3u, f->seq); return; }
    btn   = f->payload[0];
    count = f->payload[1];
    hold  = proto_get_u16(&f->payload[2]);
    gap   = proto_get_u16(&f->payload[4]);
    if (btn < 1u || btn > 5u) { note_reject(CMD_CLICK_SCHED, 4u, f->seq); return; }

    state_inj_click_sched(btn, count, hold, gap);
}

/** 连发：每 period_ms 翻转一次注入按键（0 = 关闭） */
static void cmd_turbo(const proto_frame_t *f)
{
    uint8_t  btn;
    uint16_t period;

    if (f->len < 3u) { note_reject(CMD_TURBO, 3u, f->seq); return; }
    btn    = f->payload[0];
    period = proto_get_u16(&f->payload[1]);
    if (btn < 1u || btn > 5u) { note_reject(CMD_TURBO, 4u, f->seq); return; }

    state_inj_turbo(btn, period);
}

/** 静默点击：移出去 → 点一下 → 移回原位 */
static void cmd_silent_click(const proto_frame_t *f)
{
    int16_t  dx, dy;
    uint8_t  btn;
    uint16_t hold;

    if (f->len < 7u) { note_reject(CMD_SILENT_CLICK, 3u, f->seq); return; }
    dx   = proto_get_i16(&f->payload[0]);
    dy   = proto_get_i16(&f->payload[2]);
    btn  = f->payload[4];
    hold = proto_get_u16(&f->payload[5]);
    if (btn < 1u || btn > 5u) { note_reject(CMD_SILENT_CLICK, 4u, f->seq); return; }

    state_inj_silent_click(dx, dy, btn, hold);
}

/** 多键组合：一次按下/释放/点按多个键 */
static void cmd_key_multi(const proto_frame_t *f)
{
    uint8_t n, mod, action;

    if (f->len < 3u) { note_reject(CMD_KEY_MULTI, 3u, f->seq); return; }
    n      = f->payload[0];
    mod    = f->payload[1];
    action = f->payload[2];
    if (n == 0u || n > 6u || f->len < (uint16_t)(3u + n) || action > 2u)
    {
        note_reject(CMD_KEY_MULTI, (action > 2u) ? 4u : 3u, f->seq);
        return;
    }

    state_inj_key_multi(&f->payload[3], n, mod, action, 50u);
}

/** 整帧原始鼠标（对齐参考实现的 km.mo()）：按键绝对态 + 位移直达 */
static void cmd_mouse_raw_frame(const proto_frame_t *f)
{
    uint8_t buttons;
    int16_t x, y;
    int8_t  wheel, pan, tilt;

    /* 载荷 = buttons(1) + x(2) + y(2) + wheel(1) + pan(1) + tilt(1) = **8 字节**
     * ★ 这里原来写成 9，等于永远拒收 —— 单元测试抓出来的。 */
    if (f->len < 8u) { note_reject(CMD_MOUSE_RAW_FRAME, 3u, f->seq); return; }

    buttons = f->payload[0];
    x       = proto_get_i16(&f->payload[1]);
    y       = proto_get_i16(&f->payload[3]);
    wheel   = (int8_t)f->payload[5];
    pan     = (int8_t)f->payload[6];
    tilt    = (int8_t)f->payload[7];

    state_inj_raw_frame(buttons, x, y, wheel, pan, tilt);
}

static void cmd_get_api_version(link_t *l, const proto_frame_t *f)
{
    uint8_t p[4];

    p[0] = (uint8_t)(FW_API_VERSION & 0xFFu);
    p[1] = (uint8_t)(FW_API_VERSION >> 8);
    p[2] = dev_hid_get_mode();
    p[3] = (uint8_t)(f->seq & PROTO_SEQ_MASK);

    send_resp(l, RESP_API_VERSION, f->seq, p, 4u);
}

static void cmd_get_perf(link_t *l,const proto_frame_t *f)
{
    uint32_t words[RUNTIME_PERF_WORDS];uint8_t p[RUNTIME_PERF_WORDS*4u+1u],i;
    runtime_perf_snapshot(words);
    for(i=0;i<RUNTIME_PERF_WORDS;i++)proto_put_u32(p+4u*i,words[i]);
    p[RUNTIME_PERF_WORDS*4u]=(uint8_t)(f->seq&PROTO_SEQ_MASK);
    send_resp(l,RESP_PERF,f->seq,p,sizeof(p));
}

static void cmd_get_hid_diag(link_t *l,const proto_frame_t *f)
{
    uint8_t p[64],n;
    if(f->len!=10u){note_reject(CMD_GET_HID_DIAG,3u,f->seq);send_nak(l,f->seq,NAK_BAD_LEN);return;}
    n=hid_diag_query(f->payload,f->len,p);
    p[n++]=(uint8_t)(f->seq&PROTO_SEQ_MASK);
    send_resp(l,RESP_HID_DIAG,f->seq,p,n);
}

static void cmd_get_stats(link_t *l, const proto_frame_t *f)
{
    proto_stats_t st;
    uint8_t       buf[sizeof(proto_stats_t) + RESP_SEQ_ECHO_LEN];

    dispatch_fill_stats(&st);
    memcpy(buf, &st, sizeof(st));

    /* ★ 末尾回显请求序号（与 RESP_VERSION 同一套约定） */
    buf[sizeof(proto_stats_t)] = (uint8_t)(f->seq & PROTO_SEQ_MASK);

    send_resp(l, RESP_STATS, f->seq, buf,
              (uint8_t)(sizeof(proto_stats_t) + RESP_SEQ_ECHO_LEN));
}

static void cmd_sub_async(const proto_frame_t *f)
{
    if (f->len < 1u) { return; }
    g_cfg.sub_async = (f->payload[0] != 0u) ? 1u : 0u;

    /* 订阅瞬间先推一次当前状态，避免上位机在第一次变化前"看不到初始值"。
     * ★ 走"请求"而不是直接广播：本函数在 UART 中断里，广播会一路走到
     *   WCHNET_SocketSend（库不可重入），必须交给主循环。 */
    if (g_cfg.sub_async)
    {
        s_gamepad_layout_previous=255;s_gamepad_raw_valid=0;
        dispatch_request_async_buttons();
        dispatch_request_async_keys();

        /* ★★ 订阅时把**当前**故障码与克隆状态也推一次。
         *   为什么：这两者都是"变化时才推"，而主循环首次只会推非零故障
         *   （见 main.c 的 report_fault_state）—— 于是"板子当前正常"这件事
         *   从来没有被送达过。新连上的上位机会一直显示**上一次会话**缓存下来的
         *   故障码/克隆状态（可能是几小时前的，甚至板子已经复位过）。
         *   订阅即推当前值，上位机每次连接都能拿到真相。 */
        dispatch_request_async_event(EVT_FAULT, safety_in_fault());
        dispatch_request_async_event(EVT_CLONE_STATE,
                                    (uint8_t)dev_hid_clone_active());
    }
}

static void cmd_set_identity(const proto_frame_t *f)
{
    if (f->len < 1u) { return; }
    g_cfg.ident_mode = (f->payload[0] != 0u) ? IDENT_CLONE : IDENT_LOCAL;
    if (f->len >= 5u)
    {
        /* 只改描述符里的两个字节，很轻，留在原地。
         * ★ 日志不在这里打：link_log 会走 vsnprintf（十几微秒），
         *   而本函数在 UART 中断里 —— 那点时间会直接吃掉 8K 节拍的一个预算。
         *   挪到 dispatch_task() 的延迟分支里打（那里是主循环上下文）。 */
        s_defer_vid = proto_get_u16(&f->payload[1]);
        s_defer_pid = proto_get_u16(&f->payload[3]);
        dev_hid_set_identity(s_defer_vid, s_defer_pid);
    }
    /* ★ 软重连是约 20ms 忙等，推迟到主循环（见 cmd_set_rate 的说明） */
    defer_set(DEFER_IDENTITY);
}

static void cmd_set_timeout(const proto_frame_t *f)
{
    uint16_t ms;
    if (f->len < 2u) { return; }
    ms = proto_get_u16(&f->payload[0]);
    if (ms > INJECT_IDLE_TIMEOUT_MAX) { ms = INJECT_IDLE_TIMEOUT_MAX; }
    dispatch_set_inject_timeout(ms);
}

void dispatch_set_inject_timeout(uint16_t ms)
{
    if (ms > INJECT_IDLE_TIMEOUT_MAX) { ms = INJECT_IDLE_TIMEOUT_MAX; }
    g_cfg.inject_timeout_ms = ms;
}

static void cmd_set_kbd_hold(const proto_frame_t *f)
{
    if (f->len < 2u) { return; }
    g_cfg.kbd_hold_guard_ms = proto_get_u16(&f->payload[0]);

    /* 0 = 关闭注入键盘的卡键保护（同上：留痕）。 */
    /* ★ 同上：日志交给主循环 */
}

/* ============================ 分发 ============================ */

static uint8_t validate_command(const proto_frame_t *f)
{
    uint8_t minimum = 0u;
    switch (f->cmd)
    {
    case CMD_MOVE: case CMD_MOVE_RAW: case CMD_KEY_TAP: case CMD_SET_BAUD:
        minimum = 4u; break;
    case CMD_BUTTON_ABS: case CMD_WHEEL: case CMD_SET_PASSMODE: case CMD_SET_RATE:
    case CMD_SUB_ASYNC: case CMD_SET_IDENTITY: case CMD_MOVE_BATCH:
    case CMD_SET_MODE: case CMD_QUERY_KEY:
        minimum = 1u; break;
    case CMD_BUTTON_SINGLE: case CMD_KEY_SINGLE: case CMD_MASK_BUTTON:
    case CMD_MASK_KEY: case CMD_MASK_AXIS: case CMD_MASK_KBD_TIME:
    case CMD_SET_SMOOTH: case CMD_SET_TIMEOUT: case CMD_SET_KBD_HOLD:
        minimum = 2u; break;
    case CMD_CLICK: case CMD_TURBO: case CMD_KEY_MULTI: minimum = 3u; break;
    case CMD_CLICK_SCHED: minimum = 6u; break;
    case CMD_KEY_ABS: case CMD_SILENT_CLICK: minimum = 7u; break;
    case CMD_MOUSE_RAW_FRAME: minimum = 8u; break;
    case CMD_SET_NET: minimum = 14u; break;
    case CMD_GET_HID_DIAG: minimum = 10u; break;
    case CMD_SET_GAMEPAD: minimum=GP_BASE_BYTES;break;
    case CMD_SET_GAMEPAD_CONTROLS: minimum=GP_CONTROLS_BYTES;break;
    case CMD_SET_GAMEPAD_DELAYS: minimum=GP_SWAP_DELAY_BYTES;break;
    case CMD_SET_GAMEPAD_DELAY: minimum=2u;break;
    case CMD_SET_GAMEPAD_INPUTS: minimum=GP_INPUT_EXTENSION_BYTES;break;
    case CMD_SET_GAMEPAD_RESPONSE: minimum=GP_RESPONSE_BYTES;break;
    case CMD_GET_GAMEPAD: minimum=0u;break;
    default: break;
    }
    if (f->len < minimum) { return NAK_BAD_LEN; }
    if (f->cmd == CMD_MOVE_BATCH && (uint16_t)(1u + 4u * f->payload[0]) > f->len)
    { return NAK_BAD_LEN; }
    switch (f->cmd)
    {
    case CMD_GET_HID_DIAG:
        if(f->len!=10u)return NAK_BAD_LEN;
        break;
    case CMD_BUTTON_SINGLE: case CMD_CLICK: case CMD_MASK_BUTTON:
    case CMD_CLICK_SCHED: case CMD_TURBO:
        if (f->payload[0] < 1u || f->payload[0] > 5u) { return NAK_BAD_PARAM; }
        break;
    case CMD_SILENT_CLICK:
        if (f->payload[4] < 1u || f->payload[4] > 5u) { return NAK_BAD_PARAM; }
        break;
    case CMD_KEY_MULTI:
        if (f->payload[0] < 1u || f->payload[0] > 6u || f->payload[2] > 2u)
        { return NAK_BAD_PARAM; }
        if ((uint16_t)(3u + f->payload[0]) > f->len) { return NAK_BAD_LEN; }
        break;
    case CMD_SET_GAMEPAD:
        {uint8_t decoded[GP_CONFIG_BYTES];if(!gp_decode(f->payload,f->len,decoded))return NAK_BAD_PARAM;}
        break;
    case CMD_SET_GAMEPAD_RESPONSE:
        if(f->len!=GP_RESPONSE_BYTES || !gp_response_valid(f->payload))return NAK_BAD_PARAM;
        break;
    case CMD_SET_GAMEPAD_INPUTS:
        if(f->len!=GP_INPUT_EXTENSION_BYTES || !gp_input_extension_valid(f->payload))return NAK_BAD_PARAM;
        break;
    case CMD_SET_GAMEPAD_DELAY:
        if(f->len!=2u || proto_get_u16(f->payload)>5000u)return NAK_BAD_PARAM;
        break;
    case CMD_SET_GAMEPAD_DELAYS:
        if(f->len!=GP_SWAP_DELAY_BYTES || !gp_switch_delays_valid(f->payload))return NAK_BAD_PARAM;
        break;
    case CMD_SET_GAMEPAD_CONTROLS:
        if(f->len!=GP_CONTROLS_BYTES || !gp_controls_valid(f->payload))return NAK_BAD_PARAM;
        break;
    case CMD_GET_GAMEPAD_CONTROLS:
    case CMD_GET_GAMEPAD_DELAYS:
    case CMD_GET_GAMEPAD_DELAY:
    case CMD_GET_GAMEPAD_INPUTS:
    case CMD_GET_GAMEPAD_RESPONSE:
        if(f->len)return NAK_BAD_PARAM;
        break;
    case CMD_GET_GAMEPAD:
        if(f->len>1u || (f->len && f->payload[0]!=2u))return NAK_BAD_PARAM;
        break;
    case CMD_SET_MODE:
        if (f->payload[0] > MODE_GAMEPAD) { return NAK_BAD_PARAM; }
        break;
    case CMD_SET_NET:
        if(!janus_network_valid(&f->payload[0],&f->payload[4],&f->payload[8],proto_get_u16(&f->payload[12])))
            return NAK_BAD_PARAM;
        break;
    case CMD_SET_BAUD:
        if (proto_get_u32(f->payload) < UART_BAUD_MIN ||
            proto_get_u32(f->payload) > UART_BAUD_MAX) { return NAK_BAD_PARAM; }
        if (f->len != 4u && f->len != 8u) return NAK_BAD_LEN;
        if (f->len == 8u) {
            const uint16_t guard = proto_get_u16(f->payload + 4);
            if (!proto_get_u16(f->payload + 6) ||
                (guard && (guard < 1000u || guard > 10000u))) return NAK_BAD_PARAM;
            if (guard && (s_baud_trial.active || (s_defer & DEFER_BAUD))) return NAK_BUSY;
        }
        break;
    case CMD_SAVE_CONFIG:
        if (s_baud_trial.active || ((s_defer & DEFER_BAUD) && s_defer_baud_guard))
            return NAK_BUSY;
        break;
    case CMD_MASK_AXIS:
        if (f->payload[0] > 10u || f->payload[0] == 6u || f->payload[0] == 7u) { return NAK_BAD_PARAM; }
        break;
    case CMD_SET_PASSMODE:
        if (f->payload[0] > PASS_OFF) { return NAK_BAD_PARAM; }
        break;
    case CMD_SET_RATE:
        if (f->payload[0] > RATE_8K) { return NAK_BAD_PARAM; }
        break;
    case CMD_SET_IDENTITY:
        if (f->payload[0] > IDENT_CLONE) { return NAK_BAD_PARAM; }
        if (f->len != 1u && f->len < 5u) { return NAK_BAD_LEN; }
        break;
    default: break;
    }
    return 0u;
}

static void handle_frame(link_t *l, const proto_frame_t *f)
{
    uint8_t ack_req = (f->seq & PROTO_SEQ_ACK_REQ) ? 1u : 0u;
    uint8_t handled = 1u;
    uint8_t failure_reason = NAK_UNSUPPORTED;
    uint32_t irq_state = 0u;
    uint8_t guarded;
    l->last_frame_ms = state_now_ms();

    /* ---- ★ 断连保护：静默超时后回来的第一条命令怎么处理 ----
     *
     * 曾经的做法是"拒绝"（回 NAK_BUSY）。**那是错的**，原因：
     *   Apotheosis 只在瞄准时才发命令。于是每次交战之间的停顿都会让
     *   "停顿后的第一帧修正"被拒掉；更糟的是，如果上位机是"几秒发一条"
     *   那种低频用法，**每一条都会被拒** —— 设备完全不可用。
     *
     * 正确的语义：断连保护的作用是"上位机没了就把过期状态清掉"
     * （松掉注入的键、清掉积压位移），**不是惩罚回来的命令**。
     * 命令到达本身就证明链路活着，所以：
     *
     *     超时 → 先 panic 清过期状态 → 再放行这一条
     *
     * "上位机真没了"那种情况由 1ms 节拍里的超时判定负责（那里也会 panic），
     * 两条路径合起来才是完整语义。 */
    s_inject_allowed = 1u;              /* 有命令到达 ⇒ 链路活着 */
    {
        uint32_t now = state_now_ms();
        const uint8_t silent_too_long = (uint8_t)(
            (s_last_cmd_ms != 0u) && (g_cfg.inject_timeout_ms != 0u) &&
            ((uint32_t)(now - s_last_cmd_ms) > g_cfg.inject_timeout_ms));

        if (silent_too_long)
        {
            /* 超时后回来的第一条：先清掉"上一个世界"的残留 */
            state_inj_panic();
        }

        s_last_cmd_ms = now;
    }

    /* ★ 上位机活着 ⇒ 两道卡键保护重新计时（见 state.h: state_inj_note_cmd）。
     *   卡键保护只在**命令真的断了**之后才该计满，否则正常的长按
     *   （按住 W 走路 / 按住右键开镜）会被周期性打断。 */
    state_inj_note_cmd();

    /* 统计 */
    {
        uint8_t idx = 0u;
        if (l->id == LINK_UART2) { idx = 0u; }
        else if (l->id == LINK_UART3) { idx = 1u; }
        else if (l->id == LINK_ETH) { idx = 2u; }
        s_st.rx_frames[idx]++;
    }

    /* 说明：这里**没有**"断连保护拒绝"的闸门。
     * 保护只在上面那段做"清过期状态"，不拒绝命令 —— 原因见那段注释。
     * NAK_BUSY 因此不再发送，但保留原因码定义（上位机老版本可能认识它）。 */

    {
        uint8_t invalid = validate_command(f);
        if (invalid)
        {
            s_st.cmd_bad++;
            /* Diagnostic reasons predate NAK codes: 3 = bad length, 4 =
             * bad parameter. Keep that wire format for existing clients. */
            note_reject(f->cmd, invalid == NAK_BAD_LEN ? 3u : invalid, f->seq);
            if (ack_req) { send_nak(l, f->seq, invalid); }
            return;
        }
    }

    guarded = (uint8_t)(f->cmd <= CMD_MASK_KBD_TIME || f->cmd == CMD_PANIC ||
                       f->cmd == CMD_SET_PASSMODE || f->cmd == CMD_SET_SMOOTH ||
                       f->cmd == CMD_SET_TIMEOUT || f->cmd == CMD_SET_KBD_HOLD);
    if (guarded) { irq_state = irq_guard_enter(); }
    switch (f->cmd)
    {
    /* ---- 位移 ---- */
    case CMD_MOVE:
        cmd_move(f, 0u);
        break;
    case CMD_MOVE_RAW:
        /* ★ 直达语义：开启细分时也一帧发完（docs/01 §1.4）。
         *   曾经与 CMD_MOVE 合并成同一个 case，两者行为完全一样。 */
        cmd_move(f, 1u);
        break;
    case CMD_MOVE_BATCH:
        cmd_move_batch(f);
        break;
    case CMD_CANCEL_MOVE:
        state_inj_cancel_move();
        break;

    /* ---- 鼠标按键 ---- */
    case CMD_BUTTON_ABS:    cmd_button_abs(f);    break;
    case CMD_BUTTON_SINGLE: cmd_button_single(f); break;
    case CMD_CLICK:         cmd_click(f);         break;

    /* ---- 滚轮 ---- */
    case CMD_WHEEL:         cmd_wheel(f);         break;

    /* ---- 键盘 ---- */
    case CMD_KEY_ABS:       cmd_key_abs(f);       break;
    case CMD_KEY_TAP:
        if (!cmd_key_tap(f)) { handled = 0u; failure_reason = NAK_BUSY; }
        break;
    case CMD_KEY_SINGLE:
        if (!cmd_key_single(f)) { handled = 0u; failure_reason = NAK_BUSY; }
        break;

    /* ---- 屏蔽 ---- */
    case CMD_MASK_BUTTON:   cmd_mask_button(f);   break;
    case CMD_MASK_KEY:      cmd_mask_key(f);      break;
    case CMD_MASK_AXIS:     cmd_mask_axis(f);     break;
    case CMD_MASK_KBD_TIME: cmd_mask_kbd_time(f); break;

    /* ---- 配置 ---- */
    case CMD_GET_VERSION:   cmd_get_version(l, f); break;
    case CMD_GET_STATS:     cmd_get_stats(l, f);   break;
    case CMD_GET_PERF:      cmd_get_perf(l, f);    break;
    case CMD_SET_GAMEPAD:
        if(!dev_hid_gamepad_set(f->payload,f->len))handled=0u;
        else if(dev_hid_get_mode()==MODE_GAMEPAD)defer_set(DEFER_MODE);
        break;
    case CMD_SET_GAMEPAD_RESPONSE:
        if(!dev_hid_gamepad_response_set(f->payload,f->len))handled=0u;
        break;
    case CMD_SET_GAMEPAD_INPUTS:
        if(!dev_hid_gamepad_inputs_set(f->payload,f->len))handled=0u;
        break;
    case CMD_SET_GAMEPAD_DELAY:
        if(!dev_hid_gamepad_delay_set(f->payload,f->len))handled=0u;
        break;
    case CMD_SET_GAMEPAD_DELAYS:
        if(!dev_hid_gamepad_delays_set(f->payload,f->len))handled=0u;
        break;
    case CMD_SET_GAMEPAD_CONTROLS:
        if(!dev_hid_gamepad_controls_set(f->payload,f->len))handled=0u;
        break;
    case CMD_GET_GAMEPAD_CONTROLS:{uint8_t config[GP_CONFIG_BYTES],out[GP_CONTROLS_BYTES+1];
        dev_hid_gamepad_get(config);memcpy(out,config+GP_CONTROLS,GP_CONTROLS_BYTES);out[GP_CONTROLS_BYTES]=f->seq&PROTO_SEQ_MASK;
        send_resp(l,RESP_GAMEPAD_CONTROLS,f->seq,out,sizeof(out));break;}
    case CMD_GET_GAMEPAD_DELAYS:{uint8_t config[GP_CONFIG_BYTES],out[GP_SWAP_DELAY_BYTES+1];
        dev_hid_gamepad_get(config);memcpy(out,config+GP_SWAP_DELAY,GP_SWAP_DELAY_BYTES);out[GP_SWAP_DELAY_BYTES]=f->seq&PROTO_SEQ_MASK;
        send_resp(l,RESP_GAMEPAD_DELAYS,f->seq,out,sizeof(out));break;}
    case CMD_GET_GAMEPAD_DELAY:{uint8_t config[GP_CONFIG_BYTES],out[3];
        dev_hid_gamepad_get(config);memcpy(out,config+GP_SWAP_DELAY,2);out[2]=f->seq&PROTO_SEQ_MASK;
        send_resp(l,RESP_GAMEPAD_DELAY,f->seq,out,sizeof(out));break;}
    case CMD_GET_GAMEPAD_INPUTS:{uint8_t config[GP_CONFIG_BYTES],out[GP_INPUT_EXTENSION_BYTES+1];
        dev_hid_gamepad_get(config);memcpy(out,config+GP_SWITCH_INPUTS,GP_INPUT_EXTENSION_BYTES);out[GP_INPUT_EXTENSION_BYTES]=f->seq&PROTO_SEQ_MASK;
        send_resp(l,RESP_GAMEPAD_INPUTS,f->seq,out,sizeof(out));break;}
    case CMD_GET_GAMEPAD_RESPONSE:{uint8_t config[GP_CONFIG_BYTES],out[GP_RESPONSE_BYTES+1];
        if(f->len){handled=0u;break;}
        dev_hid_gamepad_get(config);gp_response_get(config,1,out);out[GP_RESPONSE_BYTES]=f->seq&PROTO_SEQ_MASK;
        send_resp(l,RESP_GAMEPAD_RESPONSE,f->seq,out,sizeof(out));break;}
    case CMD_GET_GAMEPAD:{uint8_t config[GP_CONFIG_BYTES],out[GP_WIRE_BYTES+1];uint16_t n;
        dev_hid_gamepad_get(config);
        /* Legacy readers see the original base profile; new readers explicitly request API 9. */
        if(!f->len){memcpy(out,config,GP_BASE_BYTES);n=GP_BASE_BYTES;}
        else n=gp_encode(config,out,1);
        out[n]=f->seq&PROTO_SEQ_MASK;send_resp(l,RESP_GAMEPAD,f->seq,out,n+1u);break;}
    case CMD_GET_HID_DIAG:  cmd_get_hid_diag(l, f); break;
    case CMD_GET_NETWORK:   cmd_get_network(l, f); break;
    case CMD_SET_MODE:      cmd_set_mode(f);       break;
    case CMD_GET_API_VERSION: cmd_get_api_version(l, f); break;
    case CMD_GET_BUTTON_SRC:  cmd_get_button_src(l, f);  break;
    case CMD_QUERY_KEY:       cmd_query_key(l, f);       break;
    case CMD_GET_REJECTS:     cmd_get_rejects(l, f);     break;
    case CMD_MOUSE_RAW_FRAME: cmd_mouse_raw_frame(f);    break;
    case CMD_CLICK_SCHED:     cmd_click_sched(f);        break;
    case CMD_TURBO:           cmd_turbo(f);              break;
    case CMD_SILENT_CLICK:    cmd_silent_click(f);       break;
    case CMD_KEY_MULTI:       cmd_key_multi(f);          break;
    case CMD_SET_PASSMODE:  cmd_set_passmode(f);   break;
    case CMD_SET_RATE:      cmd_set_rate(f);       break;
    case CMD_SET_SMOOTH:    cmd_set_smooth(f);     break;
    case CMD_SET_TIMEOUT:   cmd_set_timeout(f);    break;
    case CMD_SET_NET:       cmd_set_net(f);        break;
    case CMD_SUB_ASYNC:     cmd_sub_async(f);      break;
    case CMD_SET_IDENTITY:  cmd_set_identity(f);   break;
    case CMD_SET_KBD_HOLD:  cmd_set_kbd_hold(f);   break;

    case CMD_SET_BAUD:
        {
            const uint16_t guard = f->len == 8u ? proto_get_u16(f->payload + 4) : 0u;
            const uint16_t token = f->len == 8u ? proto_get_u16(f->payload + 6) : 0u;
            const uint32_t baud = proto_get_u32(f->payload);
            if (f->len == 8u && !guard) {
                // Confirm only after the PC has received a target-rate reply.
                // Duplicate confirmation is idempotent if its ACK was lost.
                if (baud == link_serial_get_baud() &&
                    ((s_baud_trial.active && s_baud_trial.link == l->id && s_baud_trial.token == token &&
                      (uint32_t)(state_now_ms() - s_baud_trial.started) < s_baud_trial.timeout) ||
                     (!s_baud_trial.active && s_baud_trial.confirmed_link == l->id &&
                      s_baud_trial.confirmed_token == token && s_baud_trial.confirmed_baud == baud))) {
                    s_baud_trial.active = 0u;
                    s_baud_trial.confirmed_link = l->id;
                    s_baud_trial.confirmed_token = token;
                    s_baud_trial.confirmed_baud = baud;
                } else { handled = 0u; failure_reason = NAK_BAD_PARAM; }
                break;
            }
            s_baud_trial.active = 0u;
            s_baud_trial.confirmed_token = 0u;
            // The reply is queued below. The main task waits for the originating
            // UART's final stop bit before changing both UARTs together.
            s_defer_baud = baud;
            s_defer_baud_guard = guard;
            s_defer_baud_token = token;
            s_defer_baud_at = state_now_ms();
            s_defer_baud_link = l->id;
            defer_set(DEFER_BAUD);
        }
        break;

    /* ---- 维护 ----
     * ★ 这两条会**擦写 Flash**（页擦除 + 逐字编程），在中断里做既会长时间
     *   停掉 8K 节拍，也会让取指与编程抢 Flash。推迟到主循环执行。
     *   ACK 仍在中断里回（协议层不阻塞），真正的写入在下一个主循环迭代完成。 */
    case CMD_SAVE_CONFIG:   defer_set(DEFER_SAVE);  break;
    case CMD_RESET_CONFIG:  defer_set(DEFER_RESET); break;
    case CMD_PANIC:
        /* ★ 停火 = 清注入 + 全释放。
         * ★★ 但**不清故障码**（2026-10-15 二轮审计）：原来这里调 safety_clear_fault()，
         *   于是一次"停火"会把"晶振没起振 / Flash 回读失败 / 网口初始化失败"
         *   这类**硬件与自检故障**一并抹掉 —— 红灯变绿、上位机的故障码归零，
         *   而原因还在。操作性的那条（0xE6 自愈放弃）由自愈成功时自己清
         *   （见 host_hid.c 与 safety_clear_operational_fault）。 */
        state_inj_panic();
        break;
    case CMD_REBOOT:
        safety_reboot();
        break;

    default:
        /* 不认识的命令：记一条拒因（诊断用），不改任何状态 */
        note_reject(f->cmd, 2u, f->seq);
        handled = 0u;
        s_st.cmd_bad++;
        break;
    }

    if (guarded) { irq_guard_leave(irq_state); }
    if(handled){
        switch(f->cmd){
        case CMD_MOVE:case CMD_MOVE_RAW:case CMD_MOUSE_RAW_FRAME:
        case CMD_CANCEL_MOVE:case CMD_BUTTON_ABS:case CMD_BUTTON_SINGLE:
        case CMD_CLICK:case CMD_CLICK_SCHED:case CMD_TURBO:case CMD_WHEEL:
        case CMD_KEY_ABS:case CMD_KEY_SINGLE:case CMD_KEY_TAP:case CMD_KEY_MULTI:
        case CMD_MASK_BUTTON:case CMD_MASK_KEY:case CMD_MASK_AXIS:case CMD_MASK_KBD_TIME:
        case CMD_PANIC:case CMD_SET_PASSMODE:dev_hid_kick_output();break;
        default:break;
        }
    }
    if (ack_req)
    {
        if (handled) { send_ack(l, f->seq); }
        else         { send_nak(l, f->seq, failure_reason); }
    }
}

uint16_t dispatch_feed(link_t *l, const uint8_t *data, uint16_t len)
{
    proto_frame_t f;
    uint16_t i;

    /* DMA/UDP 块边界不是协议帧边界。逐字节推进，每收齐一帧就立即分发，
     * 可处理任意粘包与环形回卷，也不把 1536 字节包塞进 106 字节解析缓冲。
     * 只从主循环调用；USART ISR 不得重入同一个解析器/命令处理器。 */
    if (!data || !len) { while (proto_rx_pop(&l->rx, &f)) { handle_frame(l, &f); } return 0u; }
    for (i = 0u; i < len; i++)
    {
        if (proto_rx_feed(&l->rx, &data[i], 1u, &f))
        {
            handle_frame(l, &f);
        }
    }
    return len;
}

/* ============================ 周期 / 状态 ============================ */

void dispatch_init(void)
{
    memset(&s_st, 0, sizeof(s_st));
    s_inject_allowed = 1u;
    s_last_cmd_ms = 0u;
    s_seq_tx = 0u;
    s_defer = 0u;
    s_defer_rate = 0u;
    s_defer_vid = 0u;
    s_defer_pid = 0u;
    s_defer_baud = 0u;
    s_defer_baud_at = 0u;
    s_defer_baud_link = LINK_NONE;
    s_defer_baud_guard = s_defer_baud_token = 0u;
    memset(&s_baud_trial, 0, sizeof(s_baud_trial));
    s_async_q_head = 0u;
    s_async_q_tail = 0u;
    s_async_btn_pending = 0u;
    s_async_key_pending = 0u;s_gamepad_raw_valid=0;
    s_gamepad_layout_previous=255;
}

void dispatch_tick_1ms(void)
{
    uint32_t now = state_now_ms();

    if (s_last_cmd_ms == 0u)
    {
        s_last_cmd_ms = now;    /* 上电初始不立即判定断连 */
        return;
    }

    if (g_cfg.inject_timeout_ms == 0u)
    {
        s_inject_allowed = 1u;
        return;
    }

    if ((uint32_t)(now - s_last_cmd_ms) > g_cfg.inject_timeout_ms)
    {
        if (s_inject_allowed)
        {
            /* ★ 断连保护触发：停注入，不清透传。
             *   用户的手还要能正常用鼠标键盘 —— 这是架构要求。 */
            state_inj_panic();
            s_inject_allowed = 0u;
            /* 本函数在 TIM4 中断里：只入队，真正广播交给主循环 */
            dispatch_request_async_event(EVT_WATCHDOG, 0u);
        }
    }
    else
    {
        s_inject_allowed = 1u;
    }
}

uint8_t dispatch_inject_allowed(void)
{
    return s_inject_allowed;
}

void dispatch_fill_stats(proto_stats_t *st)
{
    uint8_t i;

    memset(st, 0, sizeof(*st));

    st->fw_ver      = FW_VERSION;
    st->pass_mode   = g_cfg.pass_mode;
    st->rate        = g_cfg.rate;
    st->link_active = link_active_id();
    st->usb_enum    = dev_hid_is_enumerated();
    st->host_devs   = g_real.present;
    /* ★ 故障码（原来这里是保留字节 pad0）：上位机据此显示"板子处于故障态"。
     *   0 = 正常；非 0 的含义见 safety.c（E1 晶振、E2 WCHNET 版本、E3 网口初始化、
     *   E4 配置回读失败、E5 配置擦除失败、F1 HardFault…）。 */
    st->fault_code  = safety_in_fault();

    for (i = 0; i < 3u; i++)
    {
        st->rx_frames[i] = s_st.rx_frames[i];
    }
    st->crc_err   = (uint32_t)g_link[0].rx.crc_err + g_link[1].rx.crc_err +
                    g_link[2].rx.crc_err + s_st.cmd_bad;
    st->drops     = state_inj_drop_events();
    st->inj_sent  = safety_stat_inj_sent();
    st->real_sent = safety_stat_real_sent();
    st->kbd_sent  = safety_stat_kbd_sent();
    st->hid_ticks = safety_stat_hid_ticks();
    {
        uint32_t idle = link_idle_ms();
        st->idle_ms = (idle == 0xFFFFFFFFu) ? 0xFFFFFFFFu : idle;
    }
}

void dispatch_async_event(uint8_t evt, uint8_t arg)
{
    uint8_t p[2];
    p[0] = evt;
    p[1] = arg;
    link_broadcast(ASYNC_EVENT, s_seq_tx++, p, 2u);
}

uint16_t dispatch_async_drop_events(void) { return s_async_q_drop; }

void dispatch_request_async_event(uint8_t evt, uint8_t arg)
{
    uint8_t next;
    /* ★★ 生产者在**两个上下文**里（中断里的命令处理器 + 主循环的链路/主机事件），
     *   所以"写条目 + 推进 head"必须在临界区里成对完成：
     *   否则两个生产者同时入队会丢掉一条（head 互相覆盖），
     *   或者消费者读到"head 已推进、条目还没写完"的槽（事件参数串台）。 */
    {
        const uint32_t cs = crit_enter();
        uint8_t h = s_async_q_head;

        next = (uint8_t)((h + 1u) % ASYNC_Q_MAX);
        if (next == s_async_q_tail)
        {
            s_async_q_drop++;
            crit_exit(cs);
            return;
        }
        s_async_q_evt[h] = evt;
        s_async_q_arg[h] = arg;
        s_async_q_head = next;
        crit_exit(cs);
    }
}

void dispatch_request_async_buttons(void)
{
    s_async_btn_pending = 1u;
}

void dispatch_request_async_keys(void)
{
    s_async_key_pending = 1u;
}

/**
 * @brief 主循环任务：把中断里"只置了标志"的事做完
 *
 * 顺序讲究：先补发异步上报（回读要及时），再执行重活（会阻塞几十毫秒）。
 */
/**
 * @brief 主循环里"把解析缓冲里剩下的帧榨干"
 *
 * ★★ 为什么必须有（2026-10-15 二轮审计发现的"命令卡住"）：
 *   `dispatch_feed()` 单次最多处理 8 帧（这是为了限制中断里的工作量）。
 *   多出来的帧会**留在解析器的缓冲里**，而**只有新字节到达时**才会再被处理
 *   （`rx_drain` 在没有新字节时直接返回）。
 *   于是一次性下发很多条命令（例如上位机连发一整批设置）时，
 *   第 9 条之后的命令会**卡在那里不动**，直到上位机碰巧又发了别的字节 ——
 *   表现为"点了应用，最后几条没生效"，而且没有任何报错。
 *
 *   这里每轮主循环都主动榨一次（不依赖新字节到达），把它彻底消掉。
 */
void dispatch_drain_inputs(void)
{
    uint8_t i;

    for (i = 0u; i < LINK_MAX; i++)
    {
        if (g_link[i].enabled != 0u)
        {
            /* n == 0：proto_rx_feed 直接返回，不解析；但 dispatch_feed 的内层
             * 循环会用 proto_rx_pop() 把缓冲里剩下的帧取出来处理。 */
            dispatch_feed(&g_link[i], NULL, 0u);
        }
    }
}

void dispatch_task(void)
{
    /* 0) 先把上一轮没处理完的帧榨干（见 dispatch_drain_inputs 的说明） */
    dispatch_drain_inputs();

    if (s_baud_trial.active &&
        (uint32_t)(state_now_ms() - s_baud_trial.started) >= s_baud_trial.timeout) {
        s_baud_trial.active = 0u;
        s_baud_trial.confirmed_token = 0u;
        link_serial_set_baud(s_baud_trial.previous);
    }

    /* Publish actual output layout before physical-key updates. This is read
     * from the mapper, never inferred from the GUI preview or toggle presses. */
    if(g_cfg.sub_async){uint8_t layout=dev_hid_gamepad_layout();if(layout!=s_gamepad_layout_previous){
        dispatch_async_event(EVT_GAMEPAD_LAYOUT,layout);s_gamepad_layout_previous=layout;}}

    if(g_cfg.sub_async){uint8_t real[20];state_real_gamepad(real);
        if(!s_gamepad_raw_valid || memcmp(s_gamepad_raw_previous,real+2,4)){
            memcpy(s_gamepad_raw_previous,real+2,4);s_gamepad_raw_valid=1;link_broadcast(ASYNC_GAMEPAD,s_seq_tx++,real+2,4);
        }}

    /* a) 按键 / 键盘变化推送（原本在 TIM5 中断里直接 link_broadcast → WCHNET） */
    if (s_async_btn_pending)
    {
        s_async_btn_pending = 0u;
        dispatch_async_buttons();
    }
    if (s_async_key_pending)
    {
        s_async_key_pending = 0u;
        dispatch_async_keys();
    }

    /* b) 事件推送（原本在 TIM4 中断里） */
    while (s_async_q_tail != s_async_q_head)
    {
        uint8_t evt = s_async_q_evt[s_async_q_tail];
        uint8_t arg = s_async_q_arg[s_async_q_tail];
        s_async_q_tail = (uint8_t)((s_async_q_tail + 1u) % ASYNC_Q_MAX);
        dispatch_async_event(evt, arg);
    }

    /* c) 重活：USB 软重连 / 上报率 / Flash
     *    ★ 用 defer_take() **一次性取走**全部待办位：既避免了"读—改—写"被中断
     *      插进来丢位，也顺手处理了"执行期间又来了新请求"（下轮再取一次）。 */
    {
        uint8_t pending = defer_take();
        uint8_t rate    = s_defer_rate;

        if (pending & DEFER_RATE)
        {
            dev_hid_set_rate(rate);
        }
        /* ★★ 身份与模式的延迟重活**合并成一次**（2026-10-15 二轮审计）。
         *
         *   原来 IDENTITY 与 MODE 各有一段一模一样的"重建克隆 + 重连"，
         *   于是上位机点"应用板子参数"（它先发模式、再发身份）时，
         *   板子会**连续重建两次、软重连两次**（每次 20ms 忙等 + 被控机重新枚举）：
         *   40ms 的额外断流，而且被控机侧连着看到两次枚举 —— 有些游戏/驱动
         *   会当成"设备换了两次"。现在两者合并：**一份克隆、一次重连**。
         *
         *   背景（为什么必须由这些分支重建克隆）：CMD_SET_IDENTITY 原来只改描述符里的
         *   两个字节就重连，`dev_hid_build_clone()` 全仓零调用者 —— 也就是说
         *   "点了克隆"从来**没有真的建过克隆**。 */
        if ((pending & (DEFER_IDENTITY | DEFER_MODE)) != 0u)
        {
            const uint8_t want_identity =
                (uint8_t)((pending & DEFER_IDENTITY) != 0u);
            const uint8_t want_mode = (uint8_t)((pending & DEFER_MODE) != 0u);

            if (g_cfg.ident_mode == IDENT_CLONE && dev_hid_get_mode()!=MODE_GAMEPAD)
            {
                const uint8_t ok = dev_hid_build_clone();
                dispatch_async_event(EVT_CLONE_STATE, ok);
            }
            else if (want_identity != 0u)
            {
                /* ★★ 这里是"关闭克隆"：必须**真的把克隆清掉**（清描述符/端点/节奏），
                 *   否则设备身份仍然来自真设备 —— 界面显示成功、游戏机那边毫无变化。 */
                dev_hid_clear_clone();
                dispatch_async_event(EVT_CLONE_STATE, 0u);   /* 克隆已关闭 */
            }
            else
            {
                /* 只换了模式、且是自带身份：没有克隆要重建，但节奏要落回去 */
                dev_hid_update_rate();
            }

            if (want_identity != 0u)
            {
                link_log("identity %04X:%04X clone=%u",
                         (unsigned)s_defer_vid, (unsigned)s_defer_pid,
                         (unsigned)dev_hid_clone_active());
            }
            if (want_mode != 0u)
            {
                link_log("mode applied: %s (interval=%u)",
                         dev_hid_get_mode()==MODE_GAMEPAD?"gamepad":(dev_hid_get_mode() == MODE_PASSTHROUGH) ? "passthrough" : "perf",
                         (unsigned)dev_hid_get_effective_interval());
            }

            /* ★ 只重连一次（两种重活合并后的唯一一次） */
            dev_hid_soft_reconnect();
        }
        report_unrepresentable();
        report_drops();
        report_config_changes();
        if (pending & DEFER_NET)
        {
            uint8_t ip[4], gw[4], mask[4];
            memcpy(ip,   (const void *)s_defer_ip,   4);
            memcpy(gw,   (const void *)s_defer_gw,   4);
            memcpy(mask, (const void *)s_defer_mask, 4);
            link_eth_reconfigure(ip, gw, mask, s_defer_port);
        }
        if ((pending & DEFER_BAUD) && !(pending & DEFER_RESET))
        {
            // Never block the USB/ETH main loop, or wait on an unopened AUX
            // log port. A stuck CTS is bounded so recovery can still proceed.
            if (link_serial_tx_idle(s_defer_baud_link) ||
                (uint32_t)(state_now_ms() - s_defer_baud_at) >= BAUD_ACK_DRAIN_MS) {
                if (s_defer_baud_guard) {
                    s_baud_trial.previous = link_serial_get_baud();
                    s_baud_trial.started = state_now_ms();
                    s_baud_trial.timeout = s_defer_baud_guard;
                    s_baud_trial.token = s_defer_baud_token;
                    s_baud_trial.link = s_defer_baud_link;
                    s_baud_trial.active = 1u;
                }
                link_serial_set_baud(s_defer_baud);
            }
            else {
                defer_set((uint8_t)(DEFER_BAUD | (pending & DEFER_SAVE)));
                pending = (uint8_t)(pending & ~DEFER_SAVE);
            }
        }
        if (pending & DEFER_SAVE)
        {
            if (s_baud_trial.active) defer_set(DEFER_SAVE);
            else cfg_store_save();
        }
        if (pending & DEFER_RESET)
        {
            s_baud_trial.active = 0u;
            s_baud_trial.confirmed_token = 0u;
            cfg_store_reset();
            cfg_store_apply();
        }
    }
}

void dispatch_async_buttons(void)
{
    uint8_t p[2];

    if (!g_cfg.sub_async) { return; }

    /* ★★ R3 的落点：real 与 inj 分开上报。
     * 上位机看得到"人手实际按了什么"（real，未被屏蔽过滤），
     * 同时看得到"程序注入了什么"（inj），两者永不混淆。 */
    p[0] = state_real_button_report();
    p[1] = state_inj_button_report();
    link_broadcast(ASYNC_BUTTON, s_seq_tx++, p, 2u);
}

void dispatch_async_keys(void)
{
    uint8_t p[7];

    if (!g_cfg.sub_async) { return; }

    p[0] = state_real_kbd_mod();
    memcpy(&p[1], state_real_kbd_keys(), 6);
    link_broadcast(ASYNC_KEY, s_seq_tx++, p, 7u);
}

uint8_t dispatch_sub_async(void)
{
    return g_cfg.sub_async;
}

uint16_t dispatch_inject_timeout(void)
{
    return g_cfg.inject_timeout_ms;
}
