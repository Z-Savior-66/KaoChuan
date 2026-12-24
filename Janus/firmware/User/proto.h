/**
 * @file    proto.h
 * @brief   YD-WCHV4X7-KIT-002 固件 —— 线协议定义（串口 / 网口 共用）
 *
 * 设计原则（对齐 Apotheosis 架构）：
 *   1. 默认 ACK-free —— 写完即返回，不阻塞控制线程（低延迟优先）
 *   2. ACK 逐帧可选（SEQ 最高位 = 请求应答位），默认不请求
 *   3. 帧定长短，解析 O(1)，无动态内存
 *   4. 序号用于丢帧检测（上位机侧统计），不做重传
 *
 * 帧结构：
 *   +--------+--------+------+------+------+-----------+--------+--------+
 *   | MAGIC0 | MAGIC1 | LEN  | SEQ  | CMD  | PAYLOAD   | CRCL   | CRCH   |
 *   |  0xA5  |  0x5C  | u8   | u8   | u8   | LEN 字节  | u16 LE (MODBUS) |
 *   +--------+--------+------+------+------+-----------+--------+--------+
 *   CRC 覆盖范围：LEN、SEQ、CMD、PAYLOAD（即从第 3 字节起 LEN+3 字节）
 *   整帧长度 = LEN + 7
 *
 * SEQ：
 *   bit7 = ACK_REQ（1 = 请求应答，0 = 不需要应答，默认 0）
 *   bit6..0 = 滚动序号（用于丢帧检测）
 *
 * 串口与网口使用**完全相同**的帧格式，链路层只负责搬运字节流，
 * 因此上位机侧只需要一套组帧/解帧代码。
 */

#ifndef __PROTO_H__
#define __PROTO_H__

#include "app_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================ 帧常量 ============================ */

#define PROTO_MAGIC0            0xA5u
#define PROTO_MAGIC1            0x5Cu
#define PROTO_HDR_LEN           5u      /* MAGIC0 MAGIC1 LEN SEQ CMD */
#define PROTO_CRC_LEN           2u
#define PROTO_OVERHEAD          (PROTO_HDR_LEN + PROTO_CRC_LEN)   /* 7 */
#define PROTO_MAX_PAYLOAD       64u
#define PROTO_MAX_FRAME         (PROTO_MAX_PAYLOAD + PROTO_OVERHEAD)

#define PROTO_SEQ_ACK_REQ       0x80u   /* SEQ bit7：请求应答 */
#define PROTO_SEQ_MASK          0x7Fu   /* SEQ bit6..0：滚动序号 */

/* ============================ 命令码 ============================ */

/* ---- 注入：位移 ---- */
#define CMD_MOVE                0x01u   /* i16 dx, i16 dy            可细分 */
#define CMD_MOVE_RAW            0x02u   /* i16 dx, i16 dy            强制直达 */
#define CMD_MOVE_BATCH          0x03u   /* u8 n, 然后 n 组 (i16,i16) 逐段回放 */
#define CMD_CANCEL_MOVE         0x05u   /* 无 payload                清空注入位移队列 */
#define CMD_MOUSE_RAW_FRAME     0x04u   /* u8 buttons, i16 x, i16 y, i8 wheel, i8 pan, i8 tilt
                                         *   整帧原始鼠标状态（对齐参考实现的 km.mo()）：
                                         *   按键是**绝对态**，位移走直达通道（不受细分影响）。
                                         *   pan/tilt 只有当前报表布局里有这两个字段才发得出去，
                                         *   没有就计入 unrepresentable 并写日志（不静默丢）。 */

/* ---- 注入：鼠标按键 ---- */
#define CMD_BUTTON_ABS          0x10u   /* u8 mask                                        */
#define CMD_BUTTON_SINGLE       0x11u   /* u8 btn(1..5), u8 down(1=按 0=松)               */
#define CMD_CLICK               0x12u   /* u8 btn, u16 down_ms       固件内定时弹起        */
#define CMD_CLICK_SCHED         0x13u   /* u8 btn, u8 count, u16 hold_ms, u16 gap_ms  连点调度 */
#define CMD_TURBO               0x14u   /* u8 btn, u16 period_ms     连发（0 = 关闭）      */
#define CMD_SILENT_CLICK        0x15u   /* i16 dx, i16 dy, u8 btn, u16 hold_ms
                                         *   静默点击：移出去 → 点一下 → 移回原位
                                         *   （对齐参考实现的 km.silent(x,y)） */

/* ---- 注入：滚轮 ---- */
#define CMD_WHEEL               0x20u   /* i8 delta                                        */

/* ---- 注入：键盘 ---- */
#define CMD_KEY_ABS             0x21u   /* u8 mod, u8 key[6]         绝对态                */
#define CMD_KEY_TAP             0x22u   /* u8 mod, u8 key, u16 hold_ms 固件内定时弹起      */
#define CMD_KEY_SINGLE          0x23u   /* u8 key, u8 down                                 */
#define CMD_KEY_MULTI           0x24u   /* u8 n(1..6), u8 mod, u8 action(0按/1放/2点), u8 keys[n] */

/* ---- 屏蔽真实输入（只作用于 real，不影响 inj） ---- */
#define CMD_MASK_BUTTON         0x30u   /* u8 btn(1..5), u8 on                             */
#define CMD_MASK_KEY            0x31u   /* u8 hid_key, u8 on                               */
#define CMD_MASK_AXIS           0x32u   /* u8 axis, u8 on
                                         *   axis: 0=X 整轴 / 1=Y 整轴 / 2=X+ / 3=X- / 4=Y+ / 5=Y-
                                         *   ★ 2..5 是**方向性**屏蔽（对齐参考实现的 mx+/mx-/my+/my-），
                                         *     0/1 保持原来的整轴语义（老上位机不受影响）。 */
#define CMD_MASK_KBD_TIME       0x33u   /* u16 ms                    0 = 立即解除          */

/* ---- 查询 / 配置 ---- */
#define CMD_GET_VERSION         0x40u   /* 无 payload                → RESP_VERSION        */
#define CMD_GET_STATS           0x41u   /* 无 payload                → RESP_STATS          */
#define CMD_SET_PASSMODE        0x42u   /* u8 mode  PASS_*                                 */
#define CMD_SET_RATE            0x43u   /* u8 rate  RATE_*            HID 上报率           */
#define CMD_SET_SMOOTH          0x44u   /* u8 on, u8 steps(1..16)                          */
#define CMD_SET_TIMEOUT         0x45u   /* u16 ms                    断连保护              */
#define CMD_SET_NET             0x46u   /* u8 ip[4], gw[4], mask[4], u16 port              */
#define CMD_SET_BAUD            0x47u   /* u32 baud; API5 optional u16 trial_ms,u16 token (trial_ms=0 confirms) */
#define CMD_SUB_ASYNC           0x48u   /* u8 on                     订阅按键异步上报      */
#define CMD_SET_IDENTITY        0x49u   /* u8 mode, u16 vid, u16 pid  设备身份策略          */
#define CMD_SET_KBD_HOLD        0x4Au   /* u16 ms                    注入键盘卡键保护时长   */

/* ---- 维护 ---- */
#define CMD_SET_MODE            0x4Bu   /* u8 mode  MODE_*   ★ 工作模式（性能/透传）      */
#define CMD_GET_API_VERSION     0x4Cu   /* 无 payload → RESP_API_VERSION（能力协商）      */
#define CMD_GET_BUTTON_SRC      0x4Du   /* 无 payload → RESP_BUTTON_SRC（三态按键来源）   */
#define CMD_QUERY_KEY           0x4Eu   /* u8 hid_key → RESP_KEY_STATE（三态按键来源）    */
#define CMD_GET_REJECTS         0x4Fu   /* 无 payload → RESP_REJECTS（被拒命令的诊断记录）*/

#define CMD_SAVE_CONFIG         0x50u   /* 无 payload                写入 Flash             */
#define CMD_RESET_CONFIG        0x51u   /* 无 payload                恢复默认              */
#define CMD_GET_PERF            0x52u   /* read-only runtime timing/counters, API 3 */
#define CMD_GET_NETWORK         0x53u   /* API 4: schema + IP/GW/mask/port/flags + seq echo */
#define CMD_GET_HID_DIAG        0x54u   /* API 6: read-only paged HID diagnostics, 10-byte request */
#define CMD_SET_GAMEPAD         0x55u   /* API7/8: 56 bytes; API9: 63-byte packed profile */
#define CMD_GET_GAMEPAD         0x56u   /* empty: base profile; {2}: API9 packed profile */
#define RESP_GAMEPAD            0x8Eu
#define CMD_SET_GAMEPAD_RESPONSE 0x57u  /* API10: switched-layout mouse response, 12 bytes */
#define CMD_GET_GAMEPAD_RESPONSE 0x58u
#define RESP_GAMEPAD_RESPONSE    0x8Fu
#define CMD_SET_GAMEPAD_INPUTS   0x59u   /* API11: seven alternate switches + real input policy */
#define CMD_GET_GAMEPAD_INPUTS   0x5Au
#define RESP_GAMEPAD_INPUTS      0x90u
#define CMD_SET_GAMEPAD_DELAY    0x5Bu  /* API12: uint16 delay ms, 0..5000 */
#define CMD_GET_GAMEPAD_DELAY    0x5Cu
#define RESP_GAMEPAD_DELAY       0x92u
#define CMD_SET_GAMEPAD_DELAYS   0x5Du  /* API13: 8 uint16 per-switch delays, 0..5000ms */
#define CMD_GET_GAMEPAD_DELAYS   0x5Eu
#define RESP_GAMEPAD_DELAYS      0x93u
#define CMD_SET_GAMEPAD_CONTROLS 0x62u /* API14: X input3, force-normal/force-swapped */
#define CMD_GET_GAMEPAD_CONTROLS 0x63u
#define RESP_GAMEPAD_CONTROLS    0x94u
#define ASYNC_GAMEPAD            0x91u   /* raw physical buttons(u16), LT(u8), RT(u8) */
#define CMD_PANIC               0x60u   /* 无 payload                停火：清注入 + 全释放  */
#define CMD_REBOOT              0x61u   /* 无 payload                                      */

/* ---- 响应 / 异步上报 ---- */
#define RESP_ACK                0x80u   /* u8 seq                    对应请求的 SEQ        */
#define RESP_NAK                0x81u   /* u8 seq, u8 reason                               */
#define RESP_VERSION            0x82u   /* 见下：11 字节，含 u32 caps                       */
#define RESP_STATS              0x83u
#define RESP_PERF               0x8Bu   /* 13 little-endian u32 words + sequence echo */
#define RESP_NETWORK            0x8Cu   /* 16-byte network state + seq echo */
#define RESP_HID_DIAG           0x8Du   /* schema/page/source/status/offset/generation + data + seq */
/* ★ 注意别撞号：0x84/0x85/0x86 是 ASYNC_*，这里从 0x87 起 */
#define RESP_API_VERSION        0x87u
#define RESP_BUTTON_SRC         0x88u   /* 5 字节：按键 1..5 的 0/1/2/3 + u8 seq 回显 */
#define RESP_KEY_STATE          0x89u   /* u8 state + u8 seq 回显                    */
#define RESP_REJECTS            0x8Au   /* u8 n，然后 n 组 {cmd, reason, seq, 0} + u8 seq 回显 */   /* u16 api + u8 mode + u8 seq 回显（见 RESP_SEQ_ECHO_LEN） */
#define ASYNC_BUTTON            0x84u   /* u8 real_mask, u8 inj_mask   真实/注入 分开上报  */
#define ASYNC_KEY               0x85u   /* u8 mod, u8 key[6]                              */
#define ASYNC_EVENT             0x86u   /* u8 evt, u8 arg              链路/枚举/错误事件   */

/* ---------------------------------------------------------------------------
 * RESP_VERSION 的 payload 布局（共 11 字节，小端）：
 *     偏移 0  u16 fw_ver
 *     偏移 2  u16 vid
 *     偏移 4  u16 pid
 *     偏移 6  u32 caps        ← 与 Apotheosis 的 mouse_driver::Capability 逐位对应
 *     偏移 10 u8  pass_mode
 * ------------------------------------------------------------------------- */
#define RESP_VERSION_LEN        11u

/* ---------------------------------------------------------------------------
 * 查询类响应（RESP_VERSION / RESP_STATS）的**序号回显**
 *
 * 负载末尾追加 1 字节 = 请求帧 SEQ 的低 7 位（PROTO_SEQ_MASK）。
 *
 * 为什么需要：线上序号只有 7 位，128 次就绕回；上位机那边"上一次查询的迟到响应"
 * 在序号绕回后可能撞上本次请求 —— 光比命令码（甚至比序号）都分不出来。
 *   加了回显之后，上位机可以要求"响应的最后一字节必须等于我这次发的 SEQ"，
 *   从根本上消除这一种歧义。
 *
 * 兼容性：上位机按"长度 >= 固定字段长度"解析，多一个字节不影响旧解析器；
 * 新上位机在**长度正好等于 字段长度+1** 时才启用这条严格判据，
 * 于是碰到没回显的老固件会自动退化成按命令码匹配。
 * ------------------------------------------------------------------------- */
#define RESP_SEQ_ECHO_LEN       1u

/* ---------------------------------------------------------------------------
 * 能力位（★ 必须与 Apotheosis 的 mouse_driver::Capability 逐位一致）
 * 来源：Apotheosis/Apotheosis/mouse/mouse_driver.h
 *
 * 上位机驱动适配层可以把读回的 caps 直接交给 IDriver::capabilities()，
 * 不需要再做任何映射 —— 这是"固件与架构对齐"的一处具体体现。
 * ------------------------------------------------------------------------- */
#define CAP_MOVE                (1u << 0)   /* kCapMove         位移          */
#define CAP_BUTTON_LEFT         (1u << 1)   /* kCapButtonLeft   左键          */
#define CAP_BUTTON_RIGHT        (1u << 2)   /* kCapButtonRight  右键          */
#define CAP_BUTTON_MIDDLE       (1u << 3)   /* kCapButtonMiddle 中键          */
#define CAP_BUTTON_SIDE         (1u << 4)   /* kCapButtonSide   侧键          */
#define CAP_WHEEL               (1u << 5)   /* kCapWheel        滚轮          */
#define CAP_KEYBOARD            (1u << 6)   /* kCapKeyboard     键盘          */
#define CAP_PHYSICAL_READ       (1u << 7)   /* kCapPhysicalRead 物理按键回读   */
#define CAP_KEYBOARD_MASK       (1u << 8)   /* kCapKeyboardMask 真实键盘屏蔽   */

/** 本固件声明支持的全部能力位 = 0x1FF（9 位全支持） */
#define FW_CAPABILITIES         ( CAP_MOVE | CAP_BUTTON_LEFT | CAP_BUTTON_RIGHT | \
                                  CAP_BUTTON_MIDDLE | CAP_BUTTON_SIDE | CAP_WHEEL | \
                                  CAP_KEYBOARD | CAP_PHYSICAL_READ | CAP_KEYBOARD_MASK )

/* NAK 原因 */
#define NAK_BAD_CRC             0x01u
#define NAK_BAD_LEN             0x02u
#define NAK_UNSUPPORTED         0x03u
#define NAK_BAD_PARAM           0x04u
#define NAK_BUSY                0x05u

/* 异步事件类型 */
#define EVT_LINK_UP             0x01u   /* u8 arg = LINK_*                                  */
#define EVT_LINK_DOWN           0x02u   /* u8 arg = LINK_*                                  */
#define EVT_USB_ENUM            0x03u   /* u8 arg = 1 枚举成功 / 0 掉线                      */
#define EVT_HOST_DEV            0x04u   /* u8 arg = bit0 键盘插入 / bit1 鼠标插入            */
#define EVT_STALL_MASK          0x05u   /* u8 arg = mask  屏蔽生效中                         */
#define EVT_WATCHDOG            0x06u   /* u8 arg = 0                                        */
#define EVT_DROPPED             0x07u   /* u8 arg = 本周期丢弃的注入位移（饱和）             */
#define EVT_PASS_MODE           0x08u   /* u8 arg = PASS_*  透传模式已切换                  */
#define EVT_INJ_GUARD           0x09u   /* u8 arg = 0  卡键保护强行释放了注入键/按键         */
#define EVT_REAL_GUARD          0x0Au   /* u8 arg = 0  透传兜底释放了真实持续态              */
#define EVT_CLONE_STATE         0x0Bu   /* u8 arg = 1 克隆生效 / 0 被拒绝并回退到自带身份    */
#define EVT_FAULT               0x0Cu   /* u8 arg = 故障码（0 表示故障已清除）              */
#define EVT_GAMEPAD_LAYOUT      0x0Du   /* API9: 0 other mode, 1 base, 3 swapped */

/* ============================ 枚举 ============================
 * 透传模式 / 上报率 / 链路 ID / 按键位 / 设备身份策略
 * 这些是【运行配置枚举】，已下沉到 app_cfg.h（state.c 等模块也要用，
 * 不该为了拿一个枚举值而依赖线协议头文件）。
 * 此处保留说明，取值见 app_cfg.h 第 6 节。
 */

/* ============================ 统计结构 ============================ */

/**
 * @brief 统计快照。RESP_STATS 的 payload 布局，全部小端。
 *
 * 注意：字段顺序即线序，不要插入填充（packed）。
 */
#ifdef _MSC_VER
#pragma pack(push, 1)
typedef struct
#else
typedef struct __attribute__((packed))
#endif
{
    uint16_t fw_ver;            /* 固件版本                */
    uint8_t  pass_mode;         /* 当前透传模式            */
    uint8_t  rate;              /* 当前上报率档位          */
    uint8_t  link_active;       /* 最近活跃链路 LINK_*     */
    uint8_t  usb_enum;          /* 设备口枚举状态          */
    uint8_t  host_devs;         /* bit0 键盘 / bit1 鼠标   */
    uint8_t  fault_code;        /* safety_in_fault()：0 = 正常，非 0 = 故障码
                                 * ★ 原来这里叫 pad0（保留字节）。改成实际字段
                                 *   **不改变布局**（同一偏移、同为 1 字节），
                                 *   但上位机终于看得到"板子处于故障态"了。 */

    uint32_t rx_frames[3];      /* 各链路收到的合法帧数    */
    uint32_t crc_err;           /* CRC 错帧数              */
    uint32_t drops;             /* 注入位移被丢弃字节数    */
    uint32_t inj_sent;          /* 已发出的注入位移事件数  */
    uint32_t real_sent;         /* 已发出的透传位移事件数  */
    uint32_t kbd_sent;          /* 已发出的键盘事件数      */
    uint32_t hid_ticks;         /* HID 输出节拍计数        */
    uint32_t idle_ms;           /* 距最近一条命令的毫秒数  */
} proto_stats_t;
#ifdef _MSC_VER
#pragma pack(pop)
#endif

/* ============================ 解析器 ============================ */

typedef struct
{
    uint8_t  buf[PROTO_MAX_FRAME + (PROTO_MAX_FRAME / 2)];
    uint16_t len;
    uint32_t crc_err;
    uint32_t ok_frames;
} proto_rx_t;

/* 已解析出的一帧 */
typedef struct
{
    uint8_t  seq;               /* 原始 SEQ（含 ACK_REQ 位） */
    uint8_t  cmd;
    uint8_t  len;
    uint8_t  payload[PROTO_MAX_PAYLOAD];
} proto_frame_t;

/* ============================ 接口 ============================ */

uint16_t proto_crc16(const uint8_t *data, uint32_t len);

/**
 * @brief  把一帧原始字节喂给解析器。
 * @return 解析出的完整帧数（0 或 1），由 out 返回。
 * @note   非阻塞、无动态内存；缓冲区满时丢弃最旧数据并计 crc_err。
 */
uint8_t proto_rx_feed(proto_rx_t *rx, const uint8_t *data, uint16_t n, proto_frame_t *out);

/**
 * @brief  不喂新字节，直接从解析器已有的缓冲里再榨一帧出来
 * @return 1 = 出一帧（out 填好），0 = 缓冲里再没有完整可用的帧
 *
 * 用途：一次 link 读里往往含**多帧**（上位机把移动+点击+按键连着写出去）。
 * 只解一帧就返回的话，剩下的帧会滞留在 rx->buf 里，等到**下一批字节**才被处理 ——
 * 一条修正的延迟因此变得不可预测，而"移动发出的时刻可标定"是架构契约。
 *
 * 注意：不能用 proto_rx_feed(rx, NULL, 0, out) 代替 —— 那条路径以 n==0 为
 * "没有新数据"直接返回 0（2026-10-15 审计发现 dispatch.c 曾经就是这么写的，
 * 于是那句"榨干缓冲"的循环其实是死代码）。
 */
uint8_t proto_rx_pop(proto_rx_t *rx, proto_frame_t *out);

/**
 * @brief 解析缓冲里还能装多少字节
 *
 * 调用方**必须先看它再喂**：一次喂入超过剩余空间时，proto_rx_feed 会为保尾部
 * 而丢掉最前面的字节（vlog 计数会涨），那是"静默丢命令"。
 * 按剩余空间分片喂，就能做到一个字节都不丢。
 */
uint16_t proto_rx_free(const proto_rx_t *rx);

/**
 * @brief  组帧到 out，返回整帧长度（= payload_len + 7）。
 * @param  ack_req 是否请求应答（写入 SEQ bit7）
 */
uint16_t proto_build(uint8_t *out, uint8_t cmd, uint8_t seq, uint8_t ack_req,
                     const uint8_t *payload, uint8_t payload_len);

/* ---- payload 打包/解包辅助（小端） ---- */
static inline void proto_put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)(v >> 8);
}
static inline void proto_put_i16(uint8_t *p, int16_t v)
{
    proto_put_u16(p, (uint16_t)v);
}
static inline void proto_put_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v);
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}
static inline uint16_t proto_get_u16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}
static inline int16_t proto_get_i16(const uint8_t *p)
{
    return (int16_t)proto_get_u16(p);
}
static inline uint32_t proto_get_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

#ifdef __cplusplus
}
#endif
#endif /* __PROTO_H__ */
