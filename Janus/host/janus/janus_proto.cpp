/**
 * @file    janus_proto.cpp
 * @brief   Janus 主机侧线协议实现
 *
 * 本文件与固件 `Janus/firmware/User/proto.c` 是同一套逻辑的两种语言实现。
 * 两者由 `tests/verify_janus_proto.sh` 做**字节级交叉验证** —— 改任何一边都要重跑。
 */

#include "janus_proto.h"
#include "../../firmware/User/network_config.h"

#include <cstring>
#include <algorithm>

namespace janus
{
GamepadConfig defaultGamepad(){GamepadConfig c{};gp_defaults(c.data());return c;}
std::string gamepadHex(const GamepadConfig& c){std::string s;const char* h="0123456789ABCDEF";for(auto b:c){s+=h[b>>4];s+=h[b&15];}return s;}
bool gamepadFromHex(const std::string& text,GamepadConfig& config){
    if(text.empty()){config=defaultGamepad();return true;}
    if(text.size()!=GP_DELAY_CONFIG_BYTES*2 && text.size()!=GP_UNIFORM_DELAY_CONFIG_BYTES*2 && text.size()!=GP_INPUT_CONFIG_BYTES*2 && text.size()!=GP_RESPONSE_CONFIG_BYTES*2 && text.size()!=GP_CONFIG_BYTES*2 && text.size()!=GP_LEGACY_CONFIG_BYTES*2 && text.size()!=GP_BASE_BYTES*2)return false;GamepadConfig c{};
    const auto nib=[](char c)->int{if(c>='0'&&c<='9')return c-'0';if(c>='A'&&c<='F')return c-'A'+10;if(c>='a'&&c<='f')return c-'a'+10;return -1;};
    for(size_t i=0;i<text.size()/2;i++){int a=nib(text[i*2]),b=nib(text[i*2+1]);if(a<0||b<0)return false;c[i]=static_cast<uint8_t>((a<<4)|b);}
    return gp_decode(c.data(),static_cast<uint16_t>(text.size()/2),config.data())!=0;
}


bool validNetworkConfig(const NetworkConfig& c) {
    return janus_network_valid(c.ip.data(),c.gateway.data(),c.mask.data(),c.port)!=0;
}
bool sameNetworkConfig(const NetworkConfig& a,const NetworkConfig& b) {
    return a.ip==b.ip && a.gateway==b.gateway && a.mask==b.mask && a.port==b.port;
}
bool parseNetworkConfig(const Frame& frame,NetworkConfig& c) {
    if(frame.cmd!=kRespNetwork || frame.payload.size()!=17u || frame.payload[0]!=1u)return false;
    std::copy_n(frame.payload.begin()+1,4,c.ip.begin());
    std::copy_n(frame.payload.begin()+5,4,c.gateway.begin());
    std::copy_n(frame.payload.begin()+9,4,c.mask.begin());
    c.port=static_cast<uint16_t>(frame.payload[13]|(static_cast<uint16_t>(frame.payload[14])<<8));
    c.flags=frame.payload[15];
    return true;
}

/* ============================ CRC ============================ */

uint16_t crc16(const uint8_t* data, size_t len)
{
    static constexpr uint16_t nibble[16]={
        0x0000,0xCC01,0xD801,0x1400,0xF001,0x3C00,0x2800,0xE401,
        0xA001,0x6C00,0x7800,0xB401,0x5000,0x9C01,0x8801,0x4400};
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; ++i)
    {
        crc ^= static_cast<uint16_t>(data[i]);
        crc=static_cast<uint16_t>((crc>>4)^nibble[crc&15u]);
        crc=static_cast<uint16_t>((crc>>4)^nibble[crc&15u]);
    }
    return crc;
}

/* ============================ 组帧 ============================ */

std::vector<uint8_t> buildFrame(uint8_t cmd, uint8_t seq, bool ackReq,
                                const std::vector<uint8_t>& payload)
{
    /* ★ LEN 字段只有一个字节，payload > kMaxPayload 会被**静默回绕**：
     *   组出来的帧长度对不上，固件按"长度非法"整帧丢弃 —— 症状只是"命令没反应"，
     *   极难定位。所以这里直接拒绝，宁可让 sendFrame() 明确失败。
     *   （返回空帧：sendFrame 对空帧返回 false，不会把坏帧发出去。） */
    if (payload.size() > kMaxPayload)
    {
        return {};
    }

    std::vector<uint8_t> f(payload.size() + kOverhead);
    buildFrameTo(f, cmd, seq, ackReq, payload);
    return f;
}

size_t buildFrameTo(std::span<uint8_t> out, uint8_t cmd, uint8_t seq, bool ackReq,
                    std::span<const uint8_t> payload)
{
    if (payload.size() > kMaxPayload || out.size() < payload.size() + kOverhead) return 0;
    // Permit a payload already placed inside the destination buffer.
    if (!payload.empty()) std::memmove(out.data() + kHeaderLen, payload.data(), payload.size());
    out[0] = kMagic0; out[1] = kMagic1; out[2] = static_cast<uint8_t>(payload.size());
    out[3] = static_cast<uint8_t>((seq & kSeqMask) | (ackReq ? kSeqAckReq : 0u));
    out[4] = cmd;
    const uint16_t crc = crc16(out.data() + 2, payload.size() + 3u);
    out[kHeaderLen + payload.size()] = static_cast<uint8_t>(crc);
    out[kHeaderLen + payload.size() + 1] = static_cast<uint8_t>(crc >> 8);
    return payload.size() + kOverhead;
}

/* ============================ 解析器 ============================ */

void Parser::reset()
{
    buf_.clear();
    ready_.clear();
    /* 统计不清 —— 它们是会话累计值，由调用方决定何时重置 */
}

void Parser::feed(const uint8_t* data, size_t n)
{
    if (n == 0)
    {
        return;
    }

    /* 缓冲上限：防止对端发垃圾把内存撑爆。
     * 正常一帧最多 71 字节，留 4 倍余量足够吸收分片与噪声。 */
    constexpr size_t kBufCap = kMaxFrame * 4u;
    if (buf_.size() + n > kBufCap)
    {
        const size_t drop = buf_.size() / 2u;
        buf_.erase(buf_.begin(), buf_.begin() + static_cast<long>(drop));
        droppedBytes_ += drop;
    }

    buf_.insert(buf_.end(), data, data + n);
    tryParse();
}

void Parser::tryParse()
{
    for (;;)
    {
        if (buf_.size() < kHeaderLen)
        {
            return;
        }

        /* 不是魔数 → 丢 1 字节重新同步（日志文本等噪声会被自动跳过） */
        if (buf_[0] != kMagic0 || buf_[1] != kMagic1)
        {
            buf_.erase(buf_.begin());
            droppedBytes_++;
            continue;
        }

        const uint8_t plen = buf_[2];
        if (plen > kMaxPayload)
        {
            /* 长度非法：丢掉这个魔数，重新找 */
            buf_.erase(buf_.begin());
            droppedBytes_++;
            continue;
        }

        const size_t total = static_cast<size_t>(plen) + kOverhead;
        if (buf_.size() < total)
        {
            return;                     /* 还没收全 */
        }

        const uint16_t crcCalc = crc16(buf_.data() + 2, static_cast<size_t>(plen) + 3u);
        const uint16_t crcWire = static_cast<uint16_t>(buf_[5u + plen] |
                                                      (buf_[6u + plen] << 8));
        if (crcCalc != crcWire)
        {
            crcErrors_++;
            buf_.erase(buf_.begin());
            droppedBytes_++;
            continue;
        }

        Frame f;
        f.seq = buf_[3];
        f.cmd = buf_[4];
        f.payload.assign(buf_.begin() + 5, buf_.begin() + 5 + plen);
        ready_.push_back(std::move(f));
        okFrames_++;

        buf_.erase(buf_.begin(), buf_.begin() + static_cast<long>(total));
    }
}

bool Parser::pop(Frame& out)
{
    if (ready_.empty())
    {
        return false;
    }
    out = std::move(ready_.front());
    ready_.erase(ready_.begin());
    return true;
}

/* ============================ 命令组帧 ============================ */

namespace cmd
{

std::vector<uint8_t> move(int16_t dx, int16_t dy, bool raw, uint8_t seq)
{
    std::vector<uint8_t> p;
    putI16(p, dx);
    putI16(p, dy);
    return buildFrame(raw ? kCmdMoveRaw : kCmdMove, seq, false, p);
}

std::vector<uint8_t> moveBatch(const std::vector<std::pair<int16_t, int16_t>>& segs, uint8_t seq)
{
    std::vector<uint8_t> p;
    const uint8_t n = static_cast<uint8_t>(segs.size() > 15u ? 15u : segs.size());
    p.push_back(n);
    for (uint8_t i = 0; i < n; ++i)
    {
        putI16(p, segs[i].first);
        putI16(p, segs[i].second);
    }
    return buildFrame(kCmdMoveBatch, seq, false, p);
}

std::vector<uint8_t> cancelMove(uint8_t seq)
{
    return buildFrame(kCmdCancelMove, seq, false, {});
}

std::vector<uint8_t> buttonAbs(uint8_t mask, uint8_t seq)
{
    return buildFrame(kCmdButtonAbs, seq, false, { static_cast<uint8_t>(mask & 0x1Fu) });
}

std::vector<uint8_t> buttonSingle(int btn, bool down, uint8_t seq)
{
    return buildFrame(kCmdButtonSingle, seq, false,
                      { static_cast<uint8_t>(btn & 0x1F), static_cast<uint8_t>(down ? 1u : 0u) });
}

std::vector<uint8_t> click(int btn, uint16_t downMs, uint8_t seq)
{
    std::vector<uint8_t> p;
    p.push_back(static_cast<uint8_t>(btn & 0x1F));
    putU16(p, downMs);
    return buildFrame(kCmdClick, seq, false, p);
}

std::vector<uint8_t> wheel(int8_t delta, uint8_t seq)
{
    return buildFrame(kCmdWheel, seq, false, { static_cast<uint8_t>(delta) });
}

std::vector<uint8_t> keyAbs(uint8_t mod, const uint8_t keys[6], uint8_t seq)
{
    std::vector<uint8_t> p;
    p.push_back(mod);
    p.insert(p.end(), keys, keys + 6);
    return buildFrame(kCmdKeyAbs, seq, false, p);
}

std::vector<uint8_t> keyTap(uint8_t mod, uint8_t key, uint16_t holdMs, uint8_t seq)
{
    std::vector<uint8_t> p;
    p.push_back(mod);
    p.push_back(key);
    putU16(p, holdMs);
    return buildFrame(kCmdKeyTap, seq, false, p);
}

std::vector<uint8_t> keySingle(uint8_t key, bool down, uint8_t seq)
{
    return buildFrame(kCmdKeySingle, seq, false,
                      { key, static_cast<uint8_t>(down ? 1u : 0u) });
}

std::vector<uint8_t> maskButton(int btn, bool on, uint8_t seq)
{
    return buildFrame(kCmdMaskButton, seq, false,
                      { static_cast<uint8_t>(btn & 0x1F), static_cast<uint8_t>(on ? 1u : 0u) });
}

std::vector<uint8_t> maskKey(uint8_t hidKey, bool on, uint8_t seq)
{
    return buildFrame(kCmdMaskKey, seq, false,
                      { hidKey, static_cast<uint8_t>(on ? 1u : 0u) });
}

std::vector<uint8_t> maskAxis(int axis, bool on, uint8_t seq)
{
    return buildFrame(kCmdMaskAxis, seq, false,
                      { static_cast<uint8_t>(axis == 0 ? 0u : 1u),
                        static_cast<uint8_t>(on ? 1u : 0u) });
}

std::vector<uint8_t> maskKbdTime(uint16_t ms, uint8_t seq)
{
    std::vector<uint8_t> p;
    putU16(p, ms);
    return buildFrame(kCmdMaskKbdTime, seq, false, p);
}

std::vector<uint8_t> getVersion(uint8_t seq)
{
    return buildFrame(kCmdGetVersion, seq, true /* 查询必须要求应答 */, {});
}

std::vector<uint8_t> getStats(uint8_t seq)
{
    return buildFrame(kCmdGetStats, seq, true, {});
}

std::vector<uint8_t> setPassMode(uint8_t mode, uint8_t seq)
{
    return buildFrame(kCmdSetPassMode, seq, false, { mode });
}

std::vector<uint8_t> setMode(uint8_t mode, uint8_t seq)
{
    return buildFrame(kCmdSetMode, seq, false, { mode });
}

std::vector<uint8_t> getApiVersion(uint8_t seq)
{
    return buildFrame(kCmdGetApiVersion, seq, false, {});
}

std::vector<uint8_t> getButtonSrc(uint8_t seq)
{
    return buildFrame(kCmdGetButtonSrc, seq, false, {});
}

std::vector<uint8_t> queryKey(uint8_t hidKey, uint8_t seq)
{
    return buildFrame(kCmdQueryKey, seq, false, { hidKey });
}

std::vector<uint8_t> getRejects(uint8_t seq)
{
    return buildFrame(kCmdGetRejects, seq, false, {});
}

std::vector<uint8_t> clickSched(uint8_t button, uint8_t count,
                                uint16_t holdMs, uint16_t gapMs, uint8_t seq)
{
    std::vector<uint8_t> p;
    p.push_back(button);
    p.push_back(count);
    putU16(p, holdMs);
    putU16(p, gapMs);
    return buildFrame(kCmdClickSched, seq, false, p);
}

std::vector<uint8_t> turbo(uint8_t button, uint16_t periodMs, uint8_t seq)
{
    std::vector<uint8_t> p;
    p.push_back(button);
    putU16(p, periodMs);
    return buildFrame(kCmdTurbo, seq, false, p);
}

std::vector<uint8_t> silentClick(int16_t dx, int16_t dy, uint8_t button,
                                 uint16_t holdMs, uint8_t seq)
{
    std::vector<uint8_t> p;
    putU16(p, static_cast<uint16_t>(dx));
    putU16(p, static_cast<uint16_t>(dy));
    p.push_back(button);
    putU16(p, holdMs);
    return buildFrame(kCmdSilentClick, seq, false, p);
}

std::vector<uint8_t> keyMulti(const uint8_t* keys, uint8_t n, uint8_t mod,
                              uint8_t action, uint8_t seq)
{
    std::vector<uint8_t> p;
    if (keys == nullptr || n == 0u) { return {}; }
    if (n > 6u) { n = 6u; }
    p.push_back(n);
    p.push_back(mod);
    p.push_back(action);
    for (uint8_t i = 0; i < n; ++i) { p.push_back(keys[i]); }
    return buildFrame(kCmdKeyMulti, seq, false, p);
}

std::vector<uint8_t> mouseRawFrame(uint8_t buttons, int16_t x, int16_t y,
                                   int8_t wheel, int8_t pan, int8_t tilt, uint8_t seq)
{
    std::vector<uint8_t> p;
    p.push_back(buttons);
    putU16(p, static_cast<uint16_t>(x));
    putU16(p, static_cast<uint16_t>(y));
    p.push_back(static_cast<uint8_t>(wheel));
    p.push_back(static_cast<uint8_t>(pan));
    p.push_back(static_cast<uint8_t>(tilt));
    return buildFrame(kCmdMouseRawFrame, seq, false, p);
}

std::vector<uint8_t> setRate(uint8_t rate, uint8_t seq)
{
    return buildFrame(kCmdSetRate, seq, false, { rate });
}

std::vector<uint8_t> setSmooth(bool on, uint8_t steps, uint8_t maxstep, uint8_t seq)
{
    return buildFrame(kCmdSetSmooth, seq, false,
                      { static_cast<uint8_t>(on ? 1u : 0u), steps, maxstep });
}

std::vector<uint8_t> setInjectTimeout(uint16_t ms, uint8_t seq)
{
    std::vector<uint8_t> p;
    putU16(p, ms);
    return buildFrame(kCmdSetTimeout, seq, false, p);
}

std::vector<uint8_t> setNet(const uint8_t ip[4], const uint8_t gw[4],
                            const uint8_t mask[4], uint16_t port, uint8_t seq)
{
    std::vector<uint8_t> p;
    p.insert(p.end(), ip, ip + 4);
    p.insert(p.end(), gw, gw + 4);
    p.insert(p.end(), mask, mask + 4);
    putU16(p, port);
    return buildFrame(kCmdSetNet, seq, true /* 改网络后要确认 */, p);
}

std::vector<uint8_t> setBaud(uint32_t baud, uint8_t seq)
{
    std::vector<uint8_t> p;
    putU32(p, baud);
    return buildFrame(kCmdSetBaud, seq, true, p);
}

std::vector<uint8_t> subAsync(bool on, uint8_t seq, bool ackReq)
{
    return buildFrame(kCmdSubAsync, seq, ackReq,
                      { static_cast<uint8_t>(on ? 1u : 0u) });
}

std::vector<uint8_t> setIdentity(uint8_t mode, uint16_t vid, uint16_t pid, uint8_t seq)
{
    std::vector<uint8_t> p;
    p.push_back(mode);
    putU16(p, vid);
    putU16(p, pid);
    return buildFrame(kCmdSetIdentity, seq, false, p);
}

std::vector<uint8_t> setKbdHold(uint16_t ms, uint8_t seq)
{
    std::vector<uint8_t> p;
    putU16(p, ms);
    return buildFrame(kCmdSetKbdHold, seq, false, p);
}

std::vector<uint8_t> saveConfig(uint8_t seq)
{
    return buildFrame(kCmdSaveConfig, seq, true, {});
}

std::vector<uint8_t> resetConfig(uint8_t seq)
{
    return buildFrame(kCmdResetConfig, seq, true, {});
}

std::vector<uint8_t> panic(uint8_t seq)
{
    /* ★ PANIC 要求应答：停火是需要确认的动作，不能"发完就当成功"。
     *   注意这里是为数不多主动要求 ACK 的地方 —— 其余全部 ACK-free 保低延迟。 */
    return buildFrame(kCmdPanic, seq, true, {});
}

std::vector<uint8_t> reboot(uint8_t seq)
{
    return buildFrame(kCmdReboot, seq, true, {});
}

} // namespace cmd

/* ============================ 解帧 ============================ */

bool parseVersion(const Frame& f, VersionInfo& out)
{
    if (f.cmd != kRespVersion || f.payload.size() < kRespVersionLen)
    {
        return false;
    }
    out.fwVer    = getU16(&f.payload[0]);
    out.vid      = getU16(&f.payload[2]);
    out.pid      = getU16(&f.payload[4]);
    out.caps     = getU32(&f.payload[6]);
    out.passMode = f.payload[10];
    return true;
}

bool parseApiVersion(const Frame& f, ApiInfo& out)
{
    if (f.cmd != kRespApiVersion || f.payload.size() < 3u) { return false; }
    out.api  = getU16(&f.payload[0]);
    out.mode = f.payload[2];
    return true;
}

bool parseButtonSrc(const Frame& f, InputSource out[5])
{
    if (f.cmd != kRespButtonSrc || f.payload.size() < 5u) { return false; }
    for (size_t i = 0; i < 5u; ++i)
    {
        const uint8_t v = f.payload[i];
        out[i] = (v <= 3u) ? static_cast<InputSource>(v) : InputSource::None;
    }
    return true;
}

bool parseKeyState(const Frame& f, InputSource& out)
{
    if (f.cmd != kRespKeyState || f.payload.empty()) { return false; }
    const uint8_t v = f.payload[0];
    out = (v <= 3u) ? static_cast<InputSource>(v) : InputSource::None;
    return true;
}

bool parseRejects(const Frame& f, RejectRecord out[8], uint8_t& count)
{
    if (f.cmd != kRespRejects || f.payload.empty()) { return false; }

    uint8_t n = f.payload[0];
    if (n > 8u) { n = 8u; }

    /* 长度必须够：1 + n*4（序号回显可选，不参与判据） */
    if (f.payload.size() < static_cast<size_t>(1u + n * 4u)) { return false; }

    for (uint8_t i = 0; i < n; ++i)
    {
        out[i].cmd    = f.payload[1u + i * 4u];
        out[i].reason = f.payload[2u + i * 4u];
        out[i].seq    = f.payload[3u + i * 4u];
    }
    count = n;
    return true;
}

bool parseStats(const Frame& f, Stats& out)
{
    if (f.cmd != kRespStats || f.payload.size() < sizeof(Stats))
    {
        return false;
    }
    std::memcpy(&out, f.payload.data(), sizeof(Stats));
    return true;
}

bool parseAsyncButton(const Frame& f, uint8_t& realMask, uint8_t& injMask)
{
    if (f.cmd != kAsyncButton || f.payload.size() < 2u)
    {
        return false;
    }
    realMask = f.payload[0];
    injMask  = f.payload[1];
    return true;
}

bool parseAsyncEvent(const Frame& f, uint8_t& evt, uint8_t& arg)
{
    if (f.cmd != kAsyncEvent || f.payload.size() < 2u)
    {
        return false;
    }
    evt = f.payload[0];
    arg = f.payload[1];
    return true;
}

const char* nakReasonName(uint8_t reason)
{
    switch (reason)
    {
    case kNakBadCrc:      return "CRC 错误";
    case kNakBadLen:      return "长度错误";
    case kNakUnsupported: return "命令不支持";
    case kNakBadParam:    return "参数错误";
    case kNakBusy:        return "忙（断连保护生效中）";
    default:              return "未知原因";
    }
}

const char* eventName(uint8_t evt)
{
    switch (evt)
    {
    case kEvtLinkUp:    return "链路已连接";
    case kEvtLinkDown:  return "链路断开";
    case kEvtUsbEnum:   return "USB 枚举状态变化";
    case kEvtHostDev:   return "主机设备变化";
    case kEvtStallMask: return "透传模式变化";
    case kEvtWatchdog:  return "断连保护触发";
    case kEvtDropped:   return "注入位移溢出";
    default:            return "未知事件";
    }
}

} // namespace janus
