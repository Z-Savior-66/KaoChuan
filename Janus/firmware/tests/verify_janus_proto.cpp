/**
 * @file    verify_janus_proto.cpp
 * @brief   ★ 固件 C 协议 ↔ 主机 C++ 协议 的字节级交叉验证
 *
 * 为什么必须有这个测试：
 *   主机和固件是**两套独立的实现**，任何一处不一致（命令码写错、CRC 覆盖范围
 *   差一字节、小端写反、结构体多一个填充字节）都会导致**命令发出去没人懂**，
 *   而且症状通常是"设备没反应"，极难定位。
 *
 *   所以这里把**固件真实的 proto.c** 和**主机真实的 janus_proto.cpp**
 *   编到同一个可执行文件里，对每个命令双向比对：
 *
 *      主机组帧 → 固件解析     （主机发得对）
 *      固件组帧 → 主机解析     （主机解得对）
 *      两边组出的字节**逐字节相同**  ← 最强的一条
 *
 * 编译（见 tests/verify_janus_proto.sh）：
 *   同时用 C 编译器编 firmware-002/User/proto.c，用 C++ 编译器编本文件 +
 *   Apotheosis/Apotheosis/mouse/janus/janus_proto.cpp，然后链接。
 */

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "janus_proto.h"

/* ---- 固件侧（C） ---- */
extern "C" {
#include "proto.h"
}

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond) do {                                                    \
        if (cond) { ++g_pass; }                                             \
        else { ++g_fail;                                                    \
            std::printf("    \033[31mFAIL\033[0m %d: %s\n", __LINE__, #cond); } \
    } while (0)

#define CHECK_EQ(a, b) do {                                                 \
        long long _a = static_cast<long long>(a);                           \
        long long _b = static_cast<long long>(b);                           \
        if (_a == _b) { ++g_pass; }                                         \
        else { ++g_fail;                                                    \
            std::printf("    \033[31mFAIL\033[0m %d: %s=%lld 期望 %s=%lld\n", \
                        __LINE__, #a, _a, #b, _b); }                        \
    } while (0)

/* ============================ 工具 ============================ */

static std::string hex(const uint8_t* p, size_t n)
{
    static const char* d = "0123456789ABCDEF";
    std::string s;
    for (size_t i = 0; i < n; ++i)
    {
        s.push_back(d[p[i] >> 4]);
        s.push_back(d[p[i] & 0x0F]);
        s.push_back(' ');
    }
    if (!s.empty()) { s.pop_back(); }
    return s;
}

/** 用固件侧组一帧 */
static std::vector<uint8_t> fwBuild(uint8_t cmd, uint8_t seq, uint8_t ackReq,
                                    const std::vector<uint8_t>& payload)
{
    uint8_t out[janus::kMaxFrame];
    const uint16_t n = proto_build(out, cmd, seq, ackReq,
                                   payload.empty() ? nullptr : payload.data(),
                                   static_cast<uint8_t>(payload.size()));
    return std::vector<uint8_t>(out, out + n);
}

/** 用固件侧解析 */
static bool fwParse(const std::vector<uint8_t>& bytes, proto_frame_t& out)
{
    proto_rx_t rx;
    std::memset(&rx, 0, sizeof(rx));
    return proto_rx_feed(&rx, bytes.data(), static_cast<uint16_t>(bytes.size()), &out) == 1u;
}

/** 用主机侧解析 */
static bool hostParse(const std::vector<uint8_t>& bytes, janus::Frame& out)
{
    janus::Parser p;
    p.feed(bytes.data(), bytes.size());
    return p.pop(out);
}

/** ★ 最强的一条：两边组出的字节必须完全一致 */
static void sameBytes(const char* name, const std::vector<uint8_t>& host,
                      const std::vector<uint8_t>& fw)
{
    if (host == fw) { ++g_pass; return; }
    ++g_fail;
    std::printf("    \033[31mFAIL\033[0m [%s] 两边组帧不一致\n", name);
    std::printf("        主机: %s\n", hex(host.data(), host.size()).c_str());
    std::printf("        固件: %s\n", hex(fw.data(), fw.size()).c_str());
}

/* ============================ 用例 ============================ */

/** 对一条命令做四重比对 */
static void roundTrip(const char* name, uint8_t cmd, const std::vector<uint8_t>& payload,
                      const std::vector<uint8_t>& hostFrame, bool ackReq = false)
{
    /* ① 两边组出的字节完全一致（注意：查询类命令会置 ACK 请求位） */
    sameBytes(name, hostFrame, fwBuild(cmd, 0, ackReq ? 1 : 0, payload));

    /* ② 固件能解析主机发的帧，且 cmd/payload 对得上 */
    {
        proto_frame_t f;
        CHECK(fwParse(hostFrame, f));
        CHECK_EQ(f.cmd, cmd);
        CHECK_EQ(f.len, payload.size());
        if (!payload.empty())
        {
            CHECK(std::memcmp(f.payload, payload.data(), payload.size()) == 0);
        }
    }

    /* ③ 主机能解析固件发的帧 */
    {
        janus::Frame f;
        CHECK(hostParse(fwBuild(cmd, 0x11, 0, payload), f));
        CHECK_EQ(f.cmd, cmd);
        CHECK_EQ(f.payload.size(), payload.size());
    }
}

static void t1_commandBytes()
{
    std::printf("  [1] 每条命令：主机组帧 == 固件组帧（逐字节）\n");
    std::vector<uint8_t> p;

    p = { 0x05, 0x00, 0xFD, 0xFF };                     /* dx=5 dy=-3 */
    roundTrip("MOVE", janus::kCmdMove, p, janus::cmd::move(5, -3));

    roundTrip("MOVE_RAW", janus::kCmdMoveRaw, p, janus::cmd::move(5, -3, true));

    p = { 0x02, 0x05, 0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00 };
    roundTrip("MOVE_BATCH", janus::kCmdMoveBatch, p,
              janus::cmd::moveBatch({ { 5, 0 }, { 6, 0 } }));

    roundTrip("CANCEL_MOVE", janus::kCmdCancelMove, {}, janus::cmd::cancelMove());

    p = { 0x03 };
    roundTrip("BUTTON_ABS", janus::kCmdButtonAbs, p, janus::cmd::buttonAbs(3));

    p = { 0x01, 0x01 };
    roundTrip("BUTTON_SINGLE", janus::kCmdButtonSingle, p, janus::cmd::buttonSingle(1, true));

    p = { 0x01, 0x2C, 0x01 };                           /* btn=1, 300ms */
    roundTrip("CLICK", janus::kCmdClick, p, janus::cmd::click(1, 300));

    p = { 0xFD };                                       /* -3 */
    roundTrip("WHEEL", janus::kCmdWheel, p, janus::cmd::wheel(-3));

    {
        uint8_t keys[6] = { 0x04, 0, 0, 0, 0, 0 };
        p = { 0x02, 0x04, 0, 0, 0, 0, 0 };
        roundTrip("KEY_ABS", janus::kCmdKeyAbs, p, janus::cmd::keyAbs(0x02, keys));
    }

    p = { 0x00, 0x1A, 0x32, 0x00 };                     /* mod=0 key='W' hold=50 */
    roundTrip("KEY_TAP", janus::kCmdKeyTap, p, janus::cmd::keyTap(0, 0x1A, 50));

    p = { 0x04, 0x01 };
    roundTrip("KEY_SINGLE", janus::kCmdKeySingle, p, janus::cmd::keySingle(0x04, true));

    p = { 0x01, 0x01 };
    roundTrip("MASK_BUTTON", janus::kCmdMaskButton, p, janus::cmd::maskButton(1, true));

    p = { 0x04, 0x01 };
    roundTrip("MASK_KEY", janus::kCmdMaskKey, p, janus::cmd::maskKey(0x04, true));

    p = { 0x00, 0x01 };
    roundTrip("MASK_AXIS(X)", janus::kCmdMaskAxis, p, janus::cmd::maskAxis(0, true));

    p = { 0x01, 0x00 };
    roundTrip("MASK_AXIS(Y off)", janus::kCmdMaskAxis, p, janus::cmd::maskAxis(1, false));

    p = { 0x28, 0x00 };                                 /* 40ms */
    roundTrip("MASK_KBD_TIME", janus::kCmdMaskKbdTime, p, janus::cmd::maskKbdTime(40));

    p = { janus::kPassMouseOnly };
    roundTrip("SET_PASSMODE", janus::kCmdSetPassMode, p,
              janus::cmd::setPassMode(janus::kPassMouseOnly));

    p = { janus::kRate8K };
    roundTrip("SET_RATE", janus::kCmdSetRate, p, janus::cmd::setRate(janus::kRate8K));

    p = { 0x01, 0x04, 0x08 };
    roundTrip("SET_SMOOTH", janus::kCmdSetSmooth, p, janus::cmd::setSmooth(true, 4, 8));

    p = { 0x64, 0x00 };                                 /* 100ms */
    roundTrip("SET_TIMEOUT", janus::kCmdSetTimeout, p, janus::cmd::setInjectTimeout(100));

    p = { 0x03, 0x00 };                                 /* u16 = 3ms */
    roundTrip("SET_KBD_HOLD", janus::kCmdSetKbdHold, p, janus::cmd::setKbdHold(3));

    p = { 0x01 };
    roundTrip("SUB_ASYNC", janus::kCmdSubAsync, p, janus::cmd::subAsync(true, 0, true), true);

    p = { janus::kIdentClone, 0x6D, 0x04, 0xC5, 0xC0 };
    roundTrip("SET_IDENTITY", janus::kCmdSetIdentity, p,
              janus::cmd::setIdentity(janus::kIdentClone, 0x046D, 0xC0C5));

    roundTrip("PANIC", janus::kCmdPanic, {}, janus::cmd::panic(), true);
    roundTrip("GET_VERSION", janus::kCmdGetVersion, {}, janus::cmd::getVersion(), true);
    roundTrip("GET_STATS", janus::kCmdGetStats, {}, janus::cmd::getStats(), true);
    roundTrip("SAVE_CONFIG", janus::kCmdSaveConfig, {}, janus::cmd::saveConfig(), true);
    roundTrip("RESET_CONFIG", janus::kCmdResetConfig, {}, janus::cmd::resetConfig(), true);
    roundTrip("REBOOT", janus::kCmdReboot, {}, janus::cmd::reboot(), true);
    {
        std::vector<uint8_t> pb;
        janus::putU32(pb, 6000000);
        roundTrip("SET_BAUD", janus::kCmdSetBaud, pb, janus::cmd::setBaud(6000000), true);
    }

    p.resize(14);
    {
        uint8_t ip[4]   = { 192, 168, 7, 2 };
        uint8_t gw[4]   = { 192, 168, 7, 1 };
        uint8_t mask[4] = { 255, 255, 255, 0 };
        std::memcpy(&p[0], ip, 4);
        std::memcpy(&p[4], gw, 4);
        std::memcpy(&p[8], mask, 4);
        p[12] = 0xE2; p[13] = 0x45;                     /* 17890 = 0x45E2，小端 */
        roundTrip("SET_NET", janus::kCmdSetNet, p,
                  janus::cmd::setNet(ip, gw, mask, 17890), true /* 要 ACK */);
    }
}

static void t2_ackBit()
{
    std::printf("  [2] ACK 请求位（默认不发，需要才置位）\n");

    /* 默认 ACK-free */
    {
        auto h = janus::cmd::move(1, 1);
        CHECK_EQ(h[3] & janus::kSeqAckReq, 0);
        sameBytes("MOVE ack-free", h, fwBuild(janus::kCmdMove, 0, 0, { 1, 0, 1, 0 }));
    }

    /* 查询类必须带 ACK */
    {
        auto h = janus::cmd::getVersion(0x21);
        CHECK_EQ(h[3] & janus::kSeqAckReq, janus::kSeqAckReq);
        CHECK_EQ(h[3] & janus::kSeqMask, 0x21);
        sameBytes("GET_VERSION ack", h, fwBuild(janus::kCmdGetVersion, 0x21, 1, {}));
    }

    /* PANIC 也要 ACK（停火需要确认） */
    {
        auto h = janus::cmd::panic(0x07);
        CHECK_EQ(h[3] & janus::kSeqAckReq, janus::kSeqAckReq);
        sameBytes("PANIC ack", h, fwBuild(janus::kCmdPanic, 0x07, 1, {}));
    }
}

static void t3_crc()
{
    std::printf("  [3] CRC 一致 + 标准向量\n");

    {
        const uint8_t v[] = "123456789";
        CHECK_EQ(janus::crc16(v, 9), 0x4B37);           /* CRC-16/MODBUS 标准值 */
        CHECK_EQ(proto_crc16(v, 9), 0x4B37);
    }

    /* 随机长度全覆盖：两边 CRC 必须相同 */
    for (int len = 0; len <= static_cast<int>(janus::kMaxPayload); ++len)
    {
        std::vector<uint8_t> d(static_cast<size_t>(len));
        for (int i = 0; i < len; ++i)
        {
            d[static_cast<size_t>(i)] = static_cast<uint8_t>((i * 37 + len * 11) & 0xFF);
        }
        CHECK_EQ(janus::crc16(d.data(), d.size()), proto_crc16(d.data(), d.size()));
    }
}

static void t4_enumValues()
{
    std::printf("  [4] 枚举值/常量与固件一致\n");
    CHECK_EQ(janus::kCmdSetGamepadControls,CMD_SET_GAMEPAD_CONTROLS);CHECK_EQ(janus::kCmdGetGamepadControls,CMD_GET_GAMEPAD_CONTROLS);CHECK_EQ(janus::kRespGamepadControls,RESP_GAMEPAD_CONTROLS);
    sameBytes("API14 controls setter",janus::buildFrame(janus::kCmdSetGamepadControls,26,true,{5,0x3a,0x3b}),fwBuild(CMD_SET_GAMEPAD_CONTROLS,26,1,{5,0x3a,0x3b}));
    CHECK_EQ(janus::kCmdSetGamepadDelays,CMD_SET_GAMEPAD_DELAYS);CHECK_EQ(janus::kCmdGetGamepadDelays,CMD_GET_GAMEPAD_DELAYS);CHECK_EQ(janus::kRespGamepadDelays,RESP_GAMEPAD_DELAYS);
    sameBytes("API13 per-key delays",janus::buildFrame(janus::kCmdSetGamepadDelays,25,true,std::vector<uint8_t>(GP_SWAP_DELAY_BYTES,0)),fwBuild(CMD_SET_GAMEPAD_DELAYS,25,1,std::vector<uint8_t>(GP_SWAP_DELAY_BYTES,0)));
    CHECK_EQ(janus::kCmdSetGamepadDelay,CMD_SET_GAMEPAD_DELAY);CHECK_EQ(janus::kCmdGetGamepadDelay,CMD_GET_GAMEPAD_DELAY);CHECK_EQ(janus::kRespGamepadDelay,RESP_GAMEPAD_DELAY);
    sameBytes("API12 delay setter",janus::buildFrame(janus::kCmdSetGamepadDelay,24,true,{0x88,0x13}),fwBuild(CMD_SET_GAMEPAD_DELAY,24,1,{0x88,0x13}));
    CHECK_EQ(janus::kCmdSetGamepadInputs,CMD_SET_GAMEPAD_INPUTS);CHECK_EQ(janus::kCmdGetGamepadInputs,CMD_GET_GAMEPAD_INPUTS);
    CHECK_EQ(janus::kRespGamepadInputs,RESP_GAMEPAD_INPUTS);CHECK_EQ(janus::kAsyncGamepad,ASYNC_GAMEPAD);
    sameBytes("API11 inputs setter",janus::buildFrame(janus::kCmdSetGamepadInputs,23,true,std::vector<uint8_t>(GP_INPUT_EXTENSION_BYTES,0)),fwBuild(CMD_SET_GAMEPAD_INPUTS,23,1,std::vector<uint8_t>(GP_INPUT_EXTENSION_BYTES,0)));
    CHECK_EQ(janus::kCmdSetGamepadResponse,CMD_SET_GAMEPAD_RESPONSE);
    CHECK_EQ(janus::kCmdGetGamepadResponse,CMD_GET_GAMEPAD_RESPONSE);
    CHECK_EQ(janus::kRespGamepadResponse,RESP_GAMEPAD_RESPONSE);
    sameBytes("API10 response setter",janus::buildFrame(janus::kCmdSetGamepadResponse,17,true,std::vector<uint8_t>(GP_RESPONSE_BYTES,0)),
              fwBuild(CMD_SET_GAMEPAD_RESPONSE,17,1,std::vector<uint8_t>(GP_RESPONSE_BYTES,0)));

    CHECK_EQ(janus::kMagic0, PROTO_MAGIC0);
    CHECK_EQ(janus::kMagic1, PROTO_MAGIC1);
    CHECK_EQ(janus::kOverhead, PROTO_OVERHEAD);
    CHECK_EQ(janus::kMaxPayload, PROTO_MAX_PAYLOAD);
    CHECK_EQ(janus::kSeqAckReq, PROTO_SEQ_ACK_REQ);
    CHECK_EQ(janus::kSeqMask, PROTO_SEQ_MASK);

    /* 命令码 */
    CHECK_EQ(janus::kCmdMove, CMD_MOVE);
    CHECK_EQ(janus::kCmdMoveRaw, CMD_MOVE_RAW);
    CHECK_EQ(janus::kCmdMoveBatch, CMD_MOVE_BATCH);
    CHECK_EQ(janus::kCmdCancelMove, CMD_CANCEL_MOVE);
    CHECK_EQ(janus::kCmdButtonAbs, CMD_BUTTON_ABS);
    CHECK_EQ(janus::kCmdButtonSingle, CMD_BUTTON_SINGLE);
    CHECK_EQ(janus::kCmdClick, CMD_CLICK);
    CHECK_EQ(janus::kCmdWheel, CMD_WHEEL);
    CHECK_EQ(janus::kCmdKeyAbs, CMD_KEY_ABS);
    CHECK_EQ(janus::kCmdKeyTap, CMD_KEY_TAP);
    CHECK_EQ(janus::kCmdKeySingle, CMD_KEY_SINGLE);
    CHECK_EQ(janus::kCmdMaskButton, CMD_MASK_BUTTON);
    CHECK_EQ(janus::kCmdMaskKey, CMD_MASK_KEY);
    CHECK_EQ(janus::kCmdMaskAxis, CMD_MASK_AXIS);
    CHECK_EQ(janus::kCmdMaskKbdTime, CMD_MASK_KBD_TIME);
    CHECK_EQ(janus::kCmdGetVersion, CMD_GET_VERSION);
    CHECK_EQ(janus::kCmdGetStats, CMD_GET_STATS);
    CHECK_EQ(janus::kCmdSetPassMode, CMD_SET_PASSMODE);
    CHECK_EQ(janus::kCmdSetRate, CMD_SET_RATE);
    CHECK_EQ(janus::kCmdSetSmooth, CMD_SET_SMOOTH);
    CHECK_EQ(janus::kCmdSetTimeout, CMD_SET_TIMEOUT);
    CHECK_EQ(janus::kCmdSetNet, CMD_SET_NET);
    CHECK_EQ(janus::kCmdSetBaud, CMD_SET_BAUD);
    CHECK_EQ(janus::kCmdSubAsync, CMD_SUB_ASYNC);
    CHECK_EQ(janus::kCmdSetIdentity, CMD_SET_IDENTITY);
    CHECK_EQ(janus::kCmdSetKbdHold, CMD_SET_KBD_HOLD);
    CHECK_EQ(janus::kCmdSaveConfig, CMD_SAVE_CONFIG);
    CHECK_EQ(janus::kCmdResetConfig, CMD_RESET_CONFIG);
    CHECK_EQ(janus::kCmdPanic, CMD_PANIC);
    CHECK_EQ(janus::kCmdReboot, CMD_REBOOT);

    /* 响应/异步 */
    CHECK_EQ(janus::kRespAck, RESP_ACK);
    CHECK_EQ(janus::kRespNak, RESP_NAK);
    CHECK_EQ(janus::kRespVersion, RESP_VERSION);
    CHECK_EQ(janus::kRespStats, RESP_STATS);
    CHECK_EQ(janus::kAsyncButton, ASYNC_BUTTON);
    CHECK_EQ(janus::kAsyncKey, ASYNC_KEY);
    CHECK_EQ(janus::kAsyncEvent, ASYNC_EVENT);
    CHECK_EQ(janus::kRespVersionLen, RESP_VERSION_LEN);
    /* ★ 序号回显的长度约定必须两侧一致（固件在查询响应末尾追加 1 字节） */
    CHECK_EQ(janus::kSeqEchoLen, RESP_SEQ_ECHO_LEN);
    CHECK_EQ(janus::kStatsLen, sizeof(proto_stats_t));
    /* ★ 事件码一致（上位机据此显示故障码 / 克隆结果） */
    CHECK_EQ(janus::kEvtFault, EVT_FAULT);
    CHECK_EQ(janus::kEvtCloneState, EVT_CLONE_STATE);
    CHECK_EQ(janus::kEvtPassMode, EVT_PASS_MODE);
    /* ★ 工作模式与 API 版本：两侧必须一致（上位机据此协商能力） */
    CHECK_EQ(janus::kModePerf, MODE_PERF);
    CHECK_EQ(janus::kModePassthrough, MODE_PASSTHROUGH);
    CHECK_EQ(janus::kCmdSetMode, CMD_SET_MODE);
    CHECK_EQ(janus::kCmdGetApiVersion, CMD_GET_API_VERSION);
    CHECK_EQ(janus::kCmdGetHidDiag, CMD_GET_HID_DIAG);
    CHECK_EQ(janus::kRespHidDiag, RESP_HID_DIAG);
    CHECK_EQ(janus::kRespApiVersion, RESP_API_VERSION);

    /* NAK 原因 / 事件 */
    CHECK_EQ(janus::kNakBadCrc, NAK_BAD_CRC);
    CHECK_EQ(janus::kNakBusy, NAK_BUSY);
    CHECK_EQ(janus::kEvtLinkUp, EVT_LINK_UP);
    CHECK_EQ(janus::kEvtWatchdog, EVT_WATCHDOG);

    /* 模式 / 上报率 / 链路 / 按键位 / 身份 */
    CHECK_EQ(janus::kPassBoth, PASS_BOTH);
    CHECK_EQ(janus::kPassOff, PASS_OFF);
    CHECK_EQ(janus::kRate1K, RATE_1K);
    CHECK_EQ(janus::kRate8K, RATE_8K);
    CHECK_EQ(janus::kLinkEth, LINK_ETH);
    CHECK_EQ(janus::kBtnLeft, BTN_L);
    CHECK_EQ(janus::kBtnSide2, BTN_S2);
    CHECK_EQ(janus::kIdentClone, IDENT_CLONE);

    /* ★ 能力位：主机 ↔ 固件 ↔ Apotheosis 的 Capability 三方一致 */
    CHECK_EQ(janus::kCapMove, CAP_MOVE);
    CHECK_EQ(janus::kCapButtonLeft, CAP_BUTTON_LEFT);
    CHECK_EQ(janus::kCapButtonRight, CAP_BUTTON_RIGHT);
    CHECK_EQ(janus::kCapButtonMiddle, CAP_BUTTON_MIDDLE);
    CHECK_EQ(janus::kCapButtonSide, CAP_BUTTON_SIDE);
    CHECK_EQ(janus::kCapWheel, CAP_WHEEL);
    CHECK_EQ(janus::kCapKeyboard, CAP_KEYBOARD);
    CHECK_EQ(janus::kCapPhysicalRead, CAP_PHYSICAL_READ);
    CHECK_EQ(janus::kCapKeyboardMask, CAP_KEYBOARD_MASK);
    {
        const uint32_t all = janus::kCapMove | janus::kCapButtonLeft | janus::kCapButtonRight |
                             janus::kCapButtonMiddle | janus::kCapButtonSide | janus::kCapWheel |
                             janus::kCapKeyboard | janus::kCapPhysicalRead | janus::kCapKeyboardMask;
        CHECK_EQ(all, FW_CAPABILITIES);
        CHECK_EQ(all, 0x1FFu);
    }
}

static void t5_statsLayout()
{
    std::printf("  [5] ★ Stats 结构体布局与固件一致（含偏移）\n");

    CHECK_EQ(sizeof(janus::Stats), sizeof(proto_stats_t));

    /* 逐字段比偏移 —— 填充字节错位会导致读到垃圾 */
    {
        janus::Stats h;
        proto_stats_t f;

        CHECK_EQ(reinterpret_cast<char*>(&h.fwVer)      - reinterpret_cast<char*>(&h),
                 reinterpret_cast<char*>(&f.fw_ver)     - reinterpret_cast<char*>(&f));
        CHECK_EQ(reinterpret_cast<char*>(&h.passMode)   - reinterpret_cast<char*>(&h),
                 reinterpret_cast<char*>(&f.pass_mode)  - reinterpret_cast<char*>(&f));
        CHECK_EQ(reinterpret_cast<char*>(&h.rate)       - reinterpret_cast<char*>(&h),
                 reinterpret_cast<char*>(&f.rate)       - reinterpret_cast<char*>(&f));
        CHECK_EQ(reinterpret_cast<char*>(&h.rxFrames)   - reinterpret_cast<char*>(&h),
                 reinterpret_cast<char*>(&f.rx_frames)  - reinterpret_cast<char*>(&f));
        CHECK_EQ(reinterpret_cast<char*>(&h.crcErr)     - reinterpret_cast<char*>(&h),
                 reinterpret_cast<char*>(&f.crc_err)    - reinterpret_cast<char*>(&f));
        CHECK_EQ(reinterpret_cast<char*>(&h.drops)      - reinterpret_cast<char*>(&h),
                 reinterpret_cast<char*>(&f.drops)      - reinterpret_cast<char*>(&f));
        CHECK_EQ(reinterpret_cast<char*>(&h.hidTicks)   - reinterpret_cast<char*>(&h),
                 reinterpret_cast<char*>(&f.hid_ticks)  - reinterpret_cast<char*>(&f));
        CHECK_EQ(reinterpret_cast<char*>(&h.idleMs)     - reinterpret_cast<char*>(&h),
                 reinterpret_cast<char*>(&f.idle_ms)    - reinterpret_cast<char*>(&f));
    }
}

static void t6_responses()
{
    std::printf("  [6] 响应/异步帧：固件组帧 → 主机解包\n");

    /* RESP_VERSION：11 字节 */
    {
        std::vector<uint8_t> pl;
        janus::putU16(pl, 0x0100);                       /* fwVer  偏移 0 */
        janus::putU16(pl, 0x046D);                       /* vid    偏移 2 */
        janus::putU16(pl, 0xC0C5);                       /* pid    偏移 4 */
        janus::putU32(pl, 0x1FF);                        /* caps   偏移 6 */
        pl.push_back(janus::kPassBoth);                  /* passMode 偏移 10 */
        CHECK_EQ(pl.size(), janus::kRespVersionLen);

        auto bytes = fwBuild(janus::kRespVersion, 0, 0, pl);
        janus::Frame f;
        CHECK(hostParse(bytes, f));

        janus::VersionInfo vi;
        CHECK(janus::parseVersion(f, vi));
        CHECK_EQ(vi.fwVer, 0x0100);
        CHECK_EQ(vi.vid, 0x046D);
        CHECK_EQ(vi.pid, 0xC0C5);
        CHECK_EQ(vi.caps, 0x1FFu);
        CHECK_EQ(vi.passMode, janus::kPassBoth);
    }

    /* ASYNC_BUTTON：real / inj 两路分开 */
    {
        auto bytes = fwBuild(janus::kAsyncButton, 0, 0, { 0x02, 0x01 });
        janus::Frame f;
        CHECK(hostParse(bytes, f));
        uint8_t realMask = 0, injMask = 0;
        CHECK(janus::parseAsyncButton(f, realMask, injMask));
        CHECK_EQ(realMask, janus::kBtnRight);            /* 人手按了右键 */
        CHECK_EQ(injMask, janus::kBtnLeft);              /* 程序注入了左键 */
    }

    /* ASYNC_EVENT */
    {
        auto bytes = fwBuild(janus::kAsyncEvent, 0, 0, { janus::kEvtWatchdog, 0 });
        janus::Frame f;
        CHECK(hostParse(bytes, f));
        uint8_t evt = 0, arg = 0;
        CHECK(janus::parseAsyncEvent(f, evt, arg));
        CHECK_EQ(evt, janus::kEvtWatchdog);
    }

    /* RESP_NAK */
    {
        auto bytes = fwBuild(janus::kRespNak, 0, 0, { 0x11, janus::kNakBusy });
        janus::Frame f;
        CHECK(hostParse(bytes, f));
        CHECK_EQ(f.cmd, janus::kRespNak);
        CHECK_EQ(f.payload[1], janus::kNakBusy);
    }
}

static void t7_robustness()
{
    std::printf("  [7] 解析器健壮性：噪声 / 分片 / CRC 错 / 超长\n");

    /* 噪声前缀（固件日志走同一条线） */
    {
        const char* junk = "#uart2 up 6000000bps\r\n";
        janus::Parser p;
        p.feed(reinterpret_cast<const uint8_t*>(junk), std::strlen(junk));
        auto good = janus::cmd::panic();
        p.feed(good.data(), good.size());
        janus::Frame f;
        CHECK(p.pop(f));
        CHECK_EQ(f.cmd, janus::kCmdPanic);
        CHECK_EQ(p.okFrames(), 1u);
    }

    /* 逐字节分片 */
    {
        auto good = janus::cmd::move(7, -7);
        janus::Parser p;
        int got = 0;
        janus::Frame f;
        for (size_t i = 0; i < good.size(); ++i)
        {
            p.feed(&good[i], 1);
            if (p.pop(f)) { ++got; }
        }
        CHECK_EQ(got, 1);
        CHECK_EQ(f.cmd, janus::kCmdMove);
        CHECK_EQ(janus::getI16(&f.payload[0]), 7);
        CHECK_EQ(janus::getI16(&f.payload[2]), -7);
    }

    /* CRC 错 → 拒绝 + 计数，且后续帧仍能解析 */
    {
        auto bad = janus::cmd::move(1, 1);
        bad.back() ^= 0xFF;
        janus::Parser p;
        p.feed(bad.data(), bad.size());
        janus::Frame f;
        CHECK(!p.pop(f));
        CHECK_EQ(p.crcErrors(), 1u);

        auto good = janus::cmd::panic();
        p.feed(good.data(), good.size());
        CHECK(p.pop(f));
        CHECK_EQ(f.cmd, janus::kCmdPanic);
    }

    /* 超长 LEN → 不再死锁 */
    {
        const uint8_t bad[8] = { 0xA5, 0x5C, 0xFF, 0, 0x01, 0, 0, 0 };
        janus::Parser p;
        p.feed(bad, sizeof(bad));
        auto good = janus::cmd::panic();
        p.feed(good.data(), good.size());
        janus::Frame f;
        CHECK(p.pop(f));
        CHECK_EQ(f.cmd, janus::kCmdPanic);
    }

    /* 固件侧的解析器也要能应付同样的噪声 */
    {
        proto_rx_t rx;
        proto_frame_t f;
        std::memset(&rx, 0, sizeof(rx));
        const char* junk = "#link up\r\n";
        proto_rx_feed(&rx, reinterpret_cast<const uint8_t*>(junk),
                      static_cast<uint16_t>(std::strlen(junk)), &f);
        auto good = janus::cmd::panic();
        CHECK_EQ(proto_rx_feed(&rx, good.data(), static_cast<uint16_t>(good.size()), &f), 1u);
        CHECK_EQ(f.cmd, CMD_PANIC);
    }
}

static void t8_ackReqBitSurvives()
{
    std::printf("  [8] ACK 请求位跨实现可见（固件能看出主机在要 ACK）\n");

    auto h = janus::cmd::getStats(0x33);
    proto_frame_t f;
    CHECK(fwParse(h, f));
    CHECK_EQ(f.cmd, CMD_GET_STATS);
    CHECK_EQ(f.seq, 0xB3);                              /* bit7 置位 + seq 0x33 */
    CHECK(f.seq & PROTO_SEQ_ACK_REQ);
    CHECK_EQ(f.seq & PROTO_SEQ_MASK, 0x33);
}

static void t9_patchedSeqBreaksCrc()
{
    std::printf("  [9] ★ 回归：组完帧再改 SEQ 会让 CRC 失配（这是个真实踩过的坑）\n");

    auto original = janus::cmd::move(3, 4);
    auto patched  = original;
    patched[3] = static_cast<uint8_t>(patched[3] | janus::kSeqAckReq);   /* 事后改字节 */

    /* 固件侧必须**拒收**被改过的帧 */
    {
        proto_rx_t rx; proto_frame_t f;
        std::memset(&rx, 0, sizeof(rx));
        CHECK_EQ(proto_rx_feed(&rx, patched.data(), static_cast<uint16_t>(patched.size()), &f), 0u);
        CHECK(rx.crc_err >= 1u);
    }
    /* 主机侧同样拒收 */
    {
        janus::Parser p; janus::Frame f;
        p.feed(patched.data(), patched.size());
        CHECK(!p.pop(f));
        CHECK(p.crcErrors() >= 1u);
    }
    /* 而"组帧时就带 ACK 位"的写法必须能通过 */
    {
        proto_rx_t rx; proto_frame_t f;
        std::memset(&rx, 0, sizeof(rx));
        auto good = janus::buildFrame(janus::kCmdMove, 0, true, { 3, 0, 4, 0 });
        CHECK_EQ(proto_rx_feed(&rx, good.data(), static_cast<uint16_t>(good.size()), &f), 1u);
        CHECK(f.seq & PROTO_SEQ_ACK_REQ);
    }
    std::printf("        结论：改帧必须重新组帧，不能就地改字节\n");
}

int main()
{
    std::printf("=== Janus 协议交叉验证：固件(C) ↔ 主机(C++) ===\n");

    t1_commandBytes();
    t2_ackBit();
    t3_crc();
    t4_enumValues();
    t5_statsLayout();
    t6_responses();
    t7_robustness();
    t8_ackReqBitSurvives();
    t9_patchedSeqBreaksCrc();

    std::printf("\n通过 %d 项，失败 %d 项  —— %s\n",
                g_pass, g_fail,
                (g_fail == 0) ? "\033[32m全部通过\033[0m" : "\033[31m有失败\033[0m");
    if (g_fail == 0)
    {
        std::printf("结论：主机侧编解码与固件**字节级一致**。\n");
    }
    return (g_fail == 0) ? 0 : 1;
}
