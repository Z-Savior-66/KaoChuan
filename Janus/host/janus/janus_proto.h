/**
 * @file    janus_proto.h
 * @brief   Janus 设备 —— 主机侧线协议编解码（纯逻辑，无平台依赖）
 *
 * ★ 本文件必须与固件的 `Janus/firmware/User/proto.h` **逐字节对齐**。
 *   任何一处不一致 = 命令发不出去或发出去没人懂。
 *
 *   所以这里有一个专门的交叉验证测试：
 *       tests/verify_janus_proto.sh
 *   它把**固件的 proto.c** 和**主机的 janus_proto.cpp** 编到一起，
 *   对同一组命令双向比对字节流 —— 跑一次就能证明两边说的是同一句话。
 *
 * 帧格式（与固件完全一致）：
 *   +--------+--------+------+------+------+-----------+--------+--------+
 *   | 0xA5   | 0x5C   | LEN  | SEQ  | CMD  | PAYLOAD   | CRC16  (LE)     |
 *   +--------+--------+------+------+------+-----------+--------+--------+
 *   CRC 覆盖：下标 2 起，共 LEN + 3 字节       整帧长度 = LEN + 7
 *
 * SEQ：bit7 = 请求应答位（默认 0）；bit6..0 = 滚动序号
 */

#pragma once

#include <cstdint>
#include "../../firmware/User/gamepad.h"
#include <array>
#include <cstddef>
#include <span>
#include <vector>
#include <string>

namespace janus
{

/* ============================ 帧常量 ============================ */

constexpr uint8_t  kMagic0        = 0xA5;
constexpr uint8_t  kMagic1        = 0x5C;
constexpr size_t   kHeaderLen     = 5;      /* MAGIC0 MAGIC1 LEN SEQ CMD */
constexpr size_t   kCrcLen        = 2;
constexpr size_t   kOverhead      = kHeaderLen + kCrcLen;   /* 7 */
constexpr size_t   kMaxPayload    = 64;
constexpr size_t   kMaxFrame      = kMaxPayload + kOverhead;

constexpr uint8_t  kSeqAckReq     = 0x80;   /* SEQ bit7 */
constexpr uint8_t  kSeqMask       = 0x7F;

/* ============================ 命令码 ============================ */

enum Cmd : uint8_t
{
    /* 注入：位移 */
    kCmdMove          = 0x01,   /* i16 dx, i16 dy                    可细分 */
    kCmdMoveRaw       = 0x02,   /* i16 dx, i16 dy                    强制直达 */
    kCmdMoveBatch     = 0x03,   /* u8 n, n×(i16 dx, i16 dy)          逐段回放 */
    kCmdCancelMove    = 0x05,   /* 无                                清空注入位移队列 */

    /* 注入：鼠标按键 */
    kCmdButtonAbs     = 0x10,   /* u8 mask                                   */
    kCmdButtonSingle  = 0x11,   /* u8 btn(1..5), u8 down                     */
    kCmdClick         = 0x12,   /* u8 btn, u16 down_ms                        */

    /* 注入：滚轮 */
    kCmdWheel         = 0x20,   /* i8 delta                                   */

    /* 注入：键盘 */
    kCmdKeyAbs        = 0x21,   /* u8 mod, u8 key[6]                          */
    kCmdKeyTap        = 0x22,   /* u8 mod, u8 key, u16 hold_ms                */
    kCmdKeySingle     = 0x23,   /* u8 key, u8 down                            */

    /* 屏蔽真实输入（只作用于真实输入，注入永不被屏蔽） */
    kCmdMaskButton    = 0x30,   /* u8 btn(1..5), u8 on                        */
    kCmdMaskKey       = 0x31,   /* u8 hid_key, u8 on                          */
    kCmdMaskAxis      = 0x32,   /* u8 axis(0=X,1=Y), u8 on                    */
    kCmdMaskKbdTime   = 0x33,   /* u16 ms  0 = 立即解除                        */

    /* 查询 / 配置 */
    kCmdGetVersion    = 0x40,
    kCmdGetStats      = 0x41,
    kCmdMouseRawFrame = 0x04,   /* u8 buttons, i16 x, i16 y, i8 wheel, i8 pan, i8 tilt */
    kCmdClickSched    = 0x13,   /* u8 btn, u8 count, u16 hold, u16 gap */
    kCmdTurbo         = 0x14,   /* u8 btn, u16 period（0 = 关）      */
    kCmdSilentClick   = 0x15,   /* i16 dx, i16 dy, u8 btn, u16 hold  */
    kCmdKeyMulti      = 0x24,   /* u8 n, u8 mod, u8 action, u8 keys[n] */
    kCmdSetMode       = 0x4B,   /* u8 mode（kModePerf / kModePassthrough） */
    kCmdGetButtonSrc  = 0x4D,   /* → kRespButtonSrc（三态按键来源）  */
    kCmdQueryKey      = 0x4E,   /* u8 hid_key → kRespKeyState        */
    kCmdGetRejects    = 0x4F,   /* → kRespRejects（被拒命令记录）    */
    kCmdGetApiVersion = 0x4C,   /* → kRespApiVersion                      */
    kCmdSetPassMode   = 0x42,   /* u8 mode                                    */
    kCmdSetRate       = 0x43,   /* u8 rate                                    */
    kCmdSetSmooth     = 0x44,   /* u8 on, u8 steps, u8 maxstep                */
    kCmdSetTimeout    = 0x45,   /* u16 ms                                     */
    kCmdSetNet        = 0x46,   /* u8 ip[4], gw[4], mask[4], u16 port         */
    kCmdSetBaud       = 0x47,   /* u32 baud; API5 optional u16 trial_ms, u16 token */
    kCmdSubAsync      = 0x48,   /* u8 on                                      */
    kCmdSetIdentity   = 0x49,   /* u8 mode, u16 vid, u16 pid                  */
    kCmdSetKbdHold    = 0x4A,   /* u16 ms                                     */

    /* 维护 */
    kCmdSaveConfig    = 0x50,
    kCmdResetConfig   = 0x51,
    kCmdGetPerf       = 0x52,   /* API 3: read-only internal timing and DMA counters */
    kCmdGetHidDiag    = 0x54,   /* API 6: paged source/endpoint diagnostics */
    kCmdGetNetwork    = 0x53,   /* API 4: network configuration readback */
    kCmdPanic         = 0x60,   /* 停火：清注入 + 释放注入键/按键，不动真实输入 */
    kCmdReboot        = 0x61,

    /* 响应 / 异步 */
    kRespAck          = 0x80,   /* u8 seq                                     */
    kRespNak          = 0x81,   /* u8 seq, u8 reason                          */
    kRespVersion      = 0x82,   /* 11 字节，见下                              */
    kRespStats        = 0x83,
    kRespPerf         = 0x8B,   /* 52 bytes + request sequence echo */
    kRespHidDiag      = 0x8D,
    kRespNetwork      = 0x8C,   /* schema/IP/GW/mask/port/flags, 16 bytes + echo */
    kRespApiVersion   = 0x87,
    kRespButtonSrc    = 0x88,   /* 5 字节 0/1/2/3 + u8 seq 回显      */
    kRespKeyState     = 0x89,   /* u8 state + u8 seq 回显            */
    kRespRejects      = 0x8A,   /* u8 n + n×{cmd,reason,seq,0} + seq 回显 */
    kAsyncButton      = 0x84,   /* u8 real_mask, u8 inj_mask                  */
    kAsyncKey         = 0x85,   /* u8 mod, u8 key[6]                          */
    kAsyncEvent       = 0x86,   /* u8 evt, u8 arg                             */
};

/* NAK 原因码 */
enum NakReason : uint8_t
{
    kNakBadCrc        = 0x01,
    kNakBadLen        = 0x02,
    kNakUnsupported   = 0x03,
    kNakBadParam      = 0x04,
    kNakBusy          = 0x05,   /* 断连保护生效中 */
};

/* 异步事件类型 */
enum Event : uint8_t
{
    kEvtLinkUp        = 0x01,
    kEvtLinkDown      = 0x02,
    kEvtUsbEnum       = 0x03,
    kEvtHostDev       = 0x04,
    kEvtStallMask     = 0x05,
    kEvtWatchdog      = 0x06,   /* 断连保护触发 */
    kEvtDropped       = 0x07,
    kEvtPassMode      = 0x08,   /* 透传模式已切换（arg = PASS_*） */
    kEvtInjGuard      = 0x09,   /* 卡键保护强行释放了注入键（arg = 累计次数） */
    kEvtRealGuard     = 0x0A,   /* 透传兜底释放了真实持续态（arg = 累计次数） */
    kEvtCloneState    = 0x0B,   /* 身份克隆结果（1 = 生效 / 0 = 被拒绝回退） */
    kEvtFault         = 0x0C,   /* ★ 故障码（arg = 故障码，0 = 已清除） */
    kEvtGamepadLayout = 0x0D,   /* API9: 0 other mode, 1 base, 3 swapped */
};

/* ============================ 枚举 ============================ */

/* 透传模式：只控制"真实输入是否透传"，注入永远开启 */
enum PassMode : uint8_t
{
    kPassBoth         = 0,
    kPassKbdOnly      = 1,
    kPassMouseOnly    = 2,
    kPassOff          = 3,
};

/* HID 上报率档位 */
enum Rate : uint8_t
{
    kRate1K           = 0,
    kRate2K           = 1,
    kRate4K           = 2,
    kRate8K           = 3,
};

/* 链路 ID */
enum LinkId : uint8_t
{
    kLinkNone         = 0,
    kLinkUart2        = 1,
    kLinkUart3        = 2,
    kLinkEth          = 3,
};

/* 鼠标按键位（与 HID 报表 bit0..bit4 对齐） */
enum Button : uint8_t
{
    kBtnLeft          = 0x01,
    kBtnRight         = 0x02,
    kBtnMiddle        = 0x04,
    kBtnSide1         = 0x08,
    kBtnSide2         = 0x10,
};

/* 设备身份策略 */
enum IdentityMode : uint8_t
{
    kIdentLocal       = 0,
    kIdentClone       = 1,
};

/* ============================ 能力位 ============================
 * ★ 与 Apotheosis 的 mouse_driver::Capability 逐位一致，
 *   也与固件 proto.h 的 CAP_* 一致。
 *   所以固件回读的 caps 可以直接交给 IDriver::capabilities()。
 */
enum Capability : uint32_t
{
    kCapMove          = 1u << 0,
    kCapButtonLeft    = 1u << 1,
    kCapButtonRight   = 1u << 2,
    kCapButtonMiddle  = 1u << 3,
    kCapButtonSide    = 1u << 4,
    kCapWheel         = 1u << 5,
    kCapKeyboard      = 1u << 6,
    kCapPhysicalRead  = 1u << 7,
    kCapKeyboardMask  = 1u << 8,
};

/* ============================ RESP_VERSION（11 字节） ============================ */

constexpr size_t kRespVersionLen = 11;

/* ============================ 工作模式（性能 / 透传） ============================
 * 与固件 app_cfg.h 的 MODE_* 必须一致（verify_janus_proto 里钉着）。
 * 性能模式 = 8K 合并（描述符改写，注入延迟最低）；
 * 透传模式 = 描述符保真（端点/间隔/序列号不动，节奏跟随真设备）。
 * ★ 切换模式会改描述符 → 被控机重新枚举，所以**只能在游戏外切**。 */
using GamepadConfig=std::array<uint8_t,GP_CONFIG_BYTES>;
GamepadConfig defaultGamepad();
std::string gamepadHex(const GamepadConfig& config);
bool gamepadFromHex(const std::string& text,GamepadConfig& config);
constexpr uint8_t kCmdSetGamepad=0x55,kCmdGetGamepad=0x56,kRespGamepad=0x8E,kModeGamepad=2;
constexpr uint8_t kCmdSetGamepadControls=0x62,kCmdGetGamepadControls=0x63,kRespGamepadControls=0x94;
constexpr uint8_t kCmdSetGamepadDelays=0x5D,kCmdGetGamepadDelays=0x5E,kRespGamepadDelays=0x93;
constexpr uint8_t kCmdSetGamepadDelay=0x5B,kCmdGetGamepadDelay=0x5C,kRespGamepadDelay=0x92;
constexpr uint8_t kCmdSetGamepadInputs=0x59,kCmdGetGamepadInputs=0x5A,kRespGamepadInputs=0x90,kAsyncGamepad=0x91;
constexpr uint8_t kCmdSetGamepadResponse=0x57,kCmdGetGamepadResponse=0x58,kRespGamepadResponse=0x8F;
constexpr uint8_t kModePerf        = 0;
constexpr uint8_t kModePassthrough = 1;

/** 固件 API 版本（能力协商）：宿主要新增/改变响应格式时 +1 */
constexpr uint16_t kApiVersionMin  = 2;

/**
 * 查询类响应（RESP_VERSION / RESP_STATS）末尾的**序号回显**长度。
 *
 * 固件在响应负载末尾追加 1 字节 = 请求 SEQ 的低 7 位。有了它，本层可以要求
 * "响应的最后一字节必须等于我这次发的序号" —— 彻底消除"迟到的同类响应
 * 被当成本次响应"（线上序号 7 位、128 次绕回，光比序号不够）。
 *
 * 兼容老固件：只有当负载长度**正好等于** 字段长度 + kSeqEchoLen 时才启用严格判据，
 * 否则退化成按命令码匹配（老固件不带回显）。
 */
constexpr size_t kSeqEchoLen = 1;

/** RESP_STATS 的字段长度（不含序号回显）：与固件的 proto_stats_t 一致 */
constexpr size_t kStatsLen = 48;

/* 其它查询响应的**字段长度**（不含末尾的序号回显）—— 用于判断"这份负载带没带回显"：
 * 带上就必须和本次请求的序号一致，否则就是迟到的同类响应。 */
constexpr size_t kApiVersionLen = 3;   /* u16 api + u8 mode            */
constexpr size_t kButtonSrcLen  = 5;   /* 按键 1..5 各 1 字节          */
constexpr size_t kKeyStateLen   = 1;   /* u8 state                      */
/* 拒因是变长：1(条数) + n*4，回显在最后 1 字节（连接层单独判） */

struct VersionInfo
{
    uint16_t   fwVer    = 0;
    uint16_t   vid      = 0;
    uint16_t   pid      = 0;
    uint32_t   caps     = 0;
    uint8_t    passMode = 0;
};

struct NetworkConfig {
    std::array<uint8_t,4> ip{}, gateway{}, mask{};
    uint16_t port=0;
    uint8_t flags=0; // bit0 network stack usable, bit1 physical link present
};
struct Frame;
bool validNetworkConfig(const NetworkConfig& config);
bool sameNetworkConfig(const NetworkConfig& a, const NetworkConfig& b);
bool parseNetworkConfig(const Frame& frame, NetworkConfig& config);

/* ============================ proto_stats_t ============================
 * ★ 与固件 packing 布局逐字段对齐，**不要插字段、不要改顺序**。
 *   固件那边是 __attribute__((packed))，所以这里是 #pragma pack(1)。
 */
#pragma pack(push, 1)
struct Stats
{
    uint16_t fwVer;
    uint8_t  passMode;
    uint8_t  rate;
    uint8_t  linkActive;
    uint8_t  usbEnum;
    uint8_t  hostDevs;
    uint8_t  faultCode;   /* 故障码：0 = 正常（固件 proto_stats_t.fault_code，
                           * 同一偏移、同为 1 字节 —— 原来这里叫 pad0） */

    uint32_t rxFrames[3];
    uint32_t crcErr;
    uint32_t drops;
    uint32_t injSent;
    uint32_t realSent;
    uint32_t kbdSent;
    uint32_t hidTicks;
    uint32_t idleMs;
};
#pragma pack(pop)

static_assert(sizeof(Stats) == 48, "Stats 布局必须与固件 proto_stats_t 一致（48 字节）");

/* ============================ 帧 ============================ */

struct Frame
{
    uint8_t seq = 0;                        /* 原始 SEQ（含 ACK_REQ 位） */
    uint8_t cmd = 0;
    std::vector<uint8_t> payload;

    bool ackRequested() const { return (seq & kSeqAckReq) != 0; }
};

/* ---- 小端打包/解包 ---- */

inline void putU16(std::vector<uint8_t>& v, uint16_t x)
{
    v.push_back(static_cast<uint8_t>(x & 0xFF));
    v.push_back(static_cast<uint8_t>(x >> 8));
}
inline void putI16(std::vector<uint8_t>& v, int16_t x) { putU16(v, static_cast<uint16_t>(x)); }
inline void putU32(std::vector<uint8_t>& v, uint32_t x)
{
    v.push_back(static_cast<uint8_t>(x));
    v.push_back(static_cast<uint8_t>(x >> 8));
    v.push_back(static_cast<uint8_t>(x >> 16));
    v.push_back(static_cast<uint8_t>(x >> 24));
}
inline uint16_t getU16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
inline int16_t  getI16(const uint8_t* p) { return static_cast<int16_t>(getU16(p)); }
inline uint32_t getU32(const uint8_t* p)
{
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

/* ============================ CRC-16/MODBUS ============================ */

/** 与固件 proto_crc16() 完全相同的实现（初值 0xFFFF，多项式 0xA001 反射） */
uint16_t crc16(const uint8_t* data, size_t len);

/* ============================ 组帧 ============================ */

/**
 * @brief 组一帧
 * @param ackReq 是否请求应答（写入 SEQ bit7）。默认 false —— 低延迟优先。
 * @return 组好的字节流；**payload 超过 kMaxPayload(64) 时返回空 vector**
 *         （LEN 只有一个字节，超限会静默回绕，固件那边按长度非法整帧丢弃）。
 */
std::vector<uint8_t> buildFrame(uint8_t cmd, uint8_t seq, bool ackReq,
                                const std::vector<uint8_t>& payload);
/** Allocation-free encoder. Returns 0 without writing if capacity/payload is invalid. */
size_t buildFrameTo(std::span<uint8_t> output, uint8_t cmd, uint8_t seq, bool ackReq,
                    std::span<const uint8_t> payload);

/* ============================ 流式解析器 ============================
 * 与固件侧同构：靠 0xA5 0x5C 同步，前面有噪声（日志文本）也能对齐。
 * 一帧最多产出一次，调用方循环喂。
 */
class Parser
{
public:
    /** 喂入原始字节；每解析出一帧就回调一次 */
    void feed(const uint8_t* data, size_t n);

    /** 取下一帧；没有返回 false */
    bool pop(Frame& out);

    uint64_t okFrames() const { return okFrames_; }
    uint64_t crcErrors() const { return crcErrors_; }
    uint64_t droppedBytes() const { return droppedBytes_; }

    void reset();

private:
    void tryParse();

    std::vector<uint8_t> buf_;
    std::vector<Frame>   ready_;
    uint64_t okFrames_   = 0;
    uint64_t crcErrors_  = 0;
    uint64_t droppedBytes_ = 0;
};

/* ============================ 便捷组帧（命令 API） ============================
 * 与固件命令一一对应，driver 层直接用这些。
 * 全部默认 ackReq = false（ACK-free，低延迟）。
 */
namespace cmd
{
    std::vector<uint8_t> move(int16_t dx, int16_t dy, bool raw = false, uint8_t seq = 0);
    std::vector<uint8_t> moveBatch(const std::vector<std::pair<int16_t, int16_t>>& segs, uint8_t seq = 0);
    std::vector<uint8_t> cancelMove(uint8_t seq = 0);

    std::vector<uint8_t> buttonAbs(uint8_t mask, uint8_t seq = 0);
    std::vector<uint8_t> buttonSingle(int btn, bool down, uint8_t seq = 0);
    std::vector<uint8_t> click(int btn, uint16_t downMs, uint8_t seq = 0);

    std::vector<uint8_t> wheel(int8_t delta, uint8_t seq = 0);

    std::vector<uint8_t> keyAbs(uint8_t mod, const uint8_t keys[6], uint8_t seq = 0);
    std::vector<uint8_t> keyTap(uint8_t mod, uint8_t key, uint16_t holdMs, uint8_t seq = 0);
    std::vector<uint8_t> keySingle(uint8_t key, bool down, uint8_t seq = 0);

    std::vector<uint8_t> maskButton(int btn, bool on, uint8_t seq = 0);
    std::vector<uint8_t> maskKey(uint8_t hidKey, bool on, uint8_t seq = 0);
    std::vector<uint8_t> maskAxis(int axis, bool on, uint8_t seq = 0);
    std::vector<uint8_t> maskKbdTime(uint16_t ms, uint8_t seq = 0);

    std::vector<uint8_t> getVersion(uint8_t seq = 0);
    std::vector<uint8_t> getStats(uint8_t seq = 0);
    std::vector<uint8_t> setPassMode(uint8_t mode, uint8_t seq = 0);
    std::vector<uint8_t> setRate(uint8_t rate, uint8_t seq = 0);
    std::vector<uint8_t> setSmooth(bool on, uint8_t steps, uint8_t maxstep, uint8_t seq = 0);
    std::vector<uint8_t> setInjectTimeout(uint16_t ms, uint8_t seq = 0);
    std::vector<uint8_t> setNet(const uint8_t ip[4], const uint8_t gw[4],
                                const uint8_t mask[4], uint16_t port, uint8_t seq = 0);
    std::vector<uint8_t> setBaud(uint32_t baud, uint8_t seq = 0);
    /**
     * @param ackReq 是否要求应答。
     *   ★ 一旦帧组好，**绝不能再事后改 SEQ 字节** —— 那会让 CRC 失配，
     *     固件按 CRC 错整帧丢弃（表现是"命令完全无反应"）。
     *     需要 ACK 就在这里传 true。
     */
    std::vector<uint8_t> subAsync(bool on, uint8_t seq = 0, bool ackReq = false);
    std::vector<uint8_t> setIdentity(uint8_t mode, uint16_t vid, uint16_t pid, uint8_t seq = 0);
    std::vector<uint8_t> setKbdHold(uint16_t ms, uint8_t seq = 0);

    /** 工作模式（kModePerf / kModePassthrough）★ 会触发板子重建克隆 + 软重连 */
    std::vector<uint8_t> setMode(uint8_t mode, uint8_t seq = 0);
    /** 能力协商：问板子 API 版本与当前模式 → kRespApiVersion */
    std::vector<uint8_t> getApiVersion(uint8_t seq = 0);

    /* ---- ★ 诊断与"玩法型"命令（对齐参考实现的能力面）---- */

    /** 三态按键来源：5 个按键各回 0/1/2/3（没按/真实/注入/两者）→ kRespButtonSrc */
    std::vector<uint8_t> getButtonSrc(uint8_t seq = 0);
    /** 单个 HID 键的三态来源 → kRespKeyState */
    std::vector<uint8_t> queryKey(uint8_t hidKey, uint8_t seq = 0);
    /** 读回被拒命令的诊断记录 → kRespRejects */
    std::vector<uint8_t> getRejects(uint8_t seq = 0);

    /** 连点调度：count 次点击，每次按住 holdMs、间隔 gapMs */
    std::vector<uint8_t> clickSched(uint8_t button, uint8_t count,
                                    uint16_t holdMs, uint16_t gapMs, uint8_t seq = 0);
    /** 连发：每 periodMs 翻转一次注入按键（0 = 关闭） */
    std::vector<uint8_t> turbo(uint8_t button, uint16_t periodMs, uint8_t seq = 0);
    /** 静默点击：移出去 → 点一下 → 移回原位（对齐参考实现的 km.silent(x,y)） */
    std::vector<uint8_t> silentClick(int16_t dx, int16_t dy, uint8_t button,
                                     uint16_t holdMs, uint8_t seq = 0);
    /** 多键组合：action 0 按下 / 1 释放 / 2 点按 */
    std::vector<uint8_t> keyMulti(const uint8_t* keys, uint8_t n, uint8_t mod,
                                  uint8_t action, uint8_t seq = 0);
    /** 整帧原始鼠标（对齐 km.mo()）：按键绝对态 + 位移直达；pan/tilt 仅在有该字段的布局下有效 */
    std::vector<uint8_t> mouseRawFrame(uint8_t buttons, int16_t x, int16_t y,
                                       int8_t wheel, int8_t pan, int8_t tilt, uint8_t seq = 0);

    std::vector<uint8_t> saveConfig(uint8_t seq = 0);
    std::vector<uint8_t> resetConfig(uint8_t seq = 0);
    std::vector<uint8_t> panic(uint8_t seq = 0);
    std::vector<uint8_t> reboot(uint8_t seq = 0);
}

/* ============================ 便捷解帧 ============================ */

/** RESP_VERSION 拆包；长度不对返回 false */
bool parseVersion(const Frame& f, VersionInfo& out);

/** RESP_STATS 拆包；长度不对返回 false */
bool parseStats(const Frame& f, Stats& out);

/** RESP_API_VERSION 拆包结果：能力协商用 */
struct ApiInfo
{
    uint16_t api  = 0;   /**< 板子固件的 API 版本 */
    uint8_t  mode = 0;   /**< 当前工作模式（kModePerf / kModePassthrough） */
};

/** 拆 RESP_API_VERSION（长度不足返回 false；兼容不带序号回显的老固件） */
bool parseApiVersion(const Frame& f, ApiInfo& out);

/** CMD_MASK_AXIS 的轴向取值（必须与固件 dispatch.c 的映射一致）
 *
 *  ★★ 编号是**向后兼容**的：0/1 与 2..5 沿用最初发布的含义，滚轮相关**追加**在 8/9/10。
 *     绝不能为了"0/1/2 连续三根轴"好写就把滚轮塞进 2 ——
 *     旧版上位机发 2（本意"屏蔽 X+"）会被新固件当成"屏蔽整个滚轮"，静默改行为。 */
enum class MaskAxis : uint8_t
{
    X = 0, Y = 1,                    /* 整轴 */
    XPlus = 2, XMinus = 3,           /* 方向（沿用最初发布） */
    YPlus = 4, YMinus = 5,
    WheelWhole = 8,                  /* ★ 新增：滚轮整轴 */
    WPlus = 9, WMinus = 10,          /* ★ 新增：滚轮方向 */
};

/** 三态来源：0 没按 / 1 只有真实 / 2 只有注入 / 3 两者 */
enum class InputSource : uint8_t { None = 0, Physical = 1, Injected = 2, Both = 3 };

/** 拆 RESP_BUTTON_SRC：按键 1..5 的来源 */
bool parseButtonSrc(const Frame& f, InputSource out[5]);

/** 拆 RESP_KEY_STATE：单键来源 */
bool parseKeyState(const Frame& f, InputSource& out);

/** 一条被拒命令的记录（诊断用） */
struct RejectRecord
{
    uint8_t cmd    = 0;
    uint8_t reason = 0;   /**< 1 CRC / 2 未知命令 / 3 载荷长度 / 4 参数越界 */
    uint8_t seq    = 0;
};

/** 拆 RESP_REJECTS（最多 8 条，按时间顺序） */
bool parseRejects(const Frame& f, RejectRecord out[8], uint8_t& count);

/** ASYNC_BUTTON 拆包：real / inj 两路分开 */
bool parseAsyncButton(const Frame& f, uint8_t& realMask, uint8_t& injMask);

/** ASYNC_EVENT 拆包 */
bool parseAsyncEvent(const Frame& f, uint8_t& evt, uint8_t& arg);

/** 异步事件/NAK 原因的可读名 */
const char* nakReasonName(uint8_t reason);
const char* eventName(uint8_t evt);

} // namespace janus
