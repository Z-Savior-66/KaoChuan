#pragma once
// P&A PRO (P&A 型号 2.0) 公开控制协议 —— 只放【与串口无关的纯逻辑】。
//
// 官方同时公开两套命令面:
//   1. P&A Native Command —— 文本命令, 形如 ".cmd(args)" 并以 "\r\n" 结尾。
//      可读性最好, 参数越界/能力不支持会回 "ERR ...", 常规集成优先用它。
//   2. Compact Binary Frame —— "5A A5 <type> <len> <seq> <payload> <crc8>",
//      无 "\r\n", 总长 6+len(6..38 字节)。字段全部小端, 有符号整数用补码。
//      用于高频控制, 代价是设备【不】逐帧回错误(不支持的分量被静默忽略)。
//
// 因此本驱动的取舍是: 只有位移(瞄准热路径)走二进制帧, 其余全部走文本命令 ——
// 让能力不支持/参数越界能在日志里留下 ERR 证据, 而不是无声无息。
//
// 本文件不碰 Windows/串口, 好让 tests/pna_protocol_test.cpp 能直接钉住协议:
// 官方文档里给了三个带 CRC 的帧示例(见下面的 kDoc* 常量与测试), 那是唯一能
// 在没有真机时验证"我们的 CRC 和字段布局跟官方一致"的锚点。
//
// 依据: https://pnalink.cc/products/pa2/api-protocol (本地存档
// docs/pnalink-pa2/api-protocol.txt)

#include <cstddef>
#include <cstdint>
#include <string>
#include <sstream>
#include <vector>

namespace mouse_driver::pna_protocol
{

// ── 串口参数 ──────────────────────────────────────────────────────────────
// 8 数据位 / 1 停止位 / 无校验 / 无流控。默认 115200, 只有这六档被公开支持;
// 其他值设备回 ERR baud_unsupported。打开串口时 DTR 与 RTS 必须保持低电平。
//
// ★ kBaudDefault 是【设备上电后的固定速率】, 也是唯一能拿来做首次握手的速率:
//   .baud(rate) 的切换不跨设备重启保存, 而设备上电只会是 115200。所以"配置里选了
//   1M/8M"并不代表可以直接按那个速率打开串口 —— 必须先 115200 建链再切速。
constexpr unsigned int kBaudDefault = 115200;

constexpr unsigned int kBaudRates[] = { 115200, 500000, 1000000, 2000000, 4000000, 8000000 };

inline bool isSupportedBaud(unsigned int rate)
{
    for (unsigned int candidate : kBaudRates)
        if (candidate == rate) return true;
    return false;
}

// 文本命令的 ASCII 字节上限, 不含结尾的 \r\n。
constexpr size_t kMaxTextCommandBytes = 160;

// 超出这个长度的行不可能来自设备, 用来兜住"乱码/掉线后无限堆积"。
constexpr size_t kMaxResponseBytes = 512;

// ── CRC-8/SMBUS ───────────────────────────────────────────────────────────
// 多项式 0x07, 初值 0x00, RefIn=false, RefOut=false, XorOut=0x00。
// 覆盖 type + len + seq + payload,【不含】两个同步字节。
inline uint8_t crc8Smbus(const uint8_t* data, size_t len)
{
    uint8_t crc = 0;
    for (size_t i = 0; i < len; ++i)
    {
        crc = static_cast<uint8_t>(crc ^ data[i]);
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc & 0x80) ? static_cast<uint8_t>((crc << 1) ^ 0x07)
                               : static_cast<uint8_t>(crc << 1);
    }
    return crc;
}

// ── Compact Binary Frame 布局 ─────────────────────────────────────────────
constexpr uint8_t kSync0 = 0x5A;
constexpr uint8_t kSync1 = 0xA5;
constexpr size_t  kPrefixBytes  = 2;  // sync0 sync1
constexpr size_t  kHeaderBytes  = 5;  // sync0 sync1 type len seq
constexpr size_t  kCrcBytes     = 1;
constexpr size_t  kMaxPayloadBytes = 32;
constexpr size_t  kMaxFrameBytes = kHeaderBytes + kMaxPayloadBytes + kCrcBytes; // 38

// 公开的 type 号。只列官方文档给第三方用的那些。
namespace frame_type
{
constexpr uint8_t kInput           = 0x01;
constexpr uint8_t kMove            = 0x02;
constexpr uint8_t kWheel           = 0x03;
constexpr uint8_t kButtons         = 0x04;
constexpr uint8_t kButton          = 0x05;
constexpr uint8_t kLock            = 0x06;
constexpr uint8_t kClick           = 0x07;
constexpr uint8_t kRelease         = 0x08;
constexpr uint8_t kBaud            = 0x09;
constexpr uint8_t kQuery           = 0x0A;
constexpr uint8_t kUnlockAll       = 0x0B;
constexpr uint8_t kEchoSet         = 0x0E;
constexpr uint8_t kModeSet         = 0x11;
constexpr uint8_t kGamepadButton   = 0x12;
constexpr uint8_t kGamepadAxis     = 0x13;
constexpr uint8_t kGamepadHat      = 0x14;
constexpr uint8_t kGamepadTrigger  = 0x15;
constexpr uint8_t kGamepadRelease  = 0x16;
}

// Compact Binary 的 QUERY selector。注意【没有】status, 公开状态只能用文本 .status()。
namespace query_id
{
constexpr uint8_t kVersion  = 0x00;
constexpr uint8_t kInfo     = 0x01;
constexpr uint8_t kEcho     = 0x03;
constexpr uint8_t kBaud     = 0x04;
constexpr uint8_t kButtons  = 0x05;
constexpr uint8_t kMode     = 0x07;
}

// 运行模式。
namespace run_mode
{
constexpr uint8_t kPassthrough   = 0;  // 默认: 只做透明透传
constexpr uint8_t kDebugControl  = 1;  // 允许串口控制 HID 输出
}

// 小端读写。用移位而不是 memcpy/union —— 字节序不能靠平台默认。
inline void putI32Le(uint8_t* out, int32_t value)
{
    const uint32_t bits = static_cast<uint32_t>(value);
    out[0] = static_cast<uint8_t>(bits & 0xFFu);
    out[1] = static_cast<uint8_t>((bits >> 8) & 0xFFu);
    out[2] = static_cast<uint8_t>((bits >> 16) & 0xFFu);
    out[3] = static_cast<uint8_t>((bits >> 24) & 0xFFu);
}

inline int32_t getI32Le(const uint8_t* in)
{
    const uint32_t bits = static_cast<uint32_t>(in[0]) |
                          (static_cast<uint32_t>(in[1]) << 8) |
                          (static_cast<uint32_t>(in[2]) << 16) |
                          (static_cast<uint32_t>(in[3]) << 24);
    return static_cast<int32_t>(bits);
}

// 成帧。返回写入 out 的字节数; 0 表示参数非法(payload 超 32 字节 / 缓冲区不够)。
inline size_t buildFrame(uint8_t type, uint8_t seq, const uint8_t* payload, size_t len,
                         uint8_t* out, size_t outCapacity)
{
    if (out == nullptr || len > kMaxPayloadBytes) return 0;
    const size_t total = kHeaderBytes + len + kCrcBytes;
    if (outCapacity < total) return 0;
    out[0] = kSync0;
    out[1] = kSync1;
    out[2] = type;
    out[3] = static_cast<uint8_t>(len);
    out[4] = seq;
    for (size_t i = 0; i < len; ++i) out[kHeaderBytes + i] = payload[i];
    // CRC 从 type 开始算, 不含两个同步字节。
    out[kHeaderBytes + len] = crc8Smbus(out + kPrefixBytes, 3 + len);
    return total;
}

// MOVE(0x02): dx/dy 是完整 i32 —— 这正是热路径走二进制的原因, 文本参数与
// INPUT 帧都没这么宽(INPUT 的 dx/dy 只有 i16)。
inline size_t buildMoveFrame(int32_t dx, int32_t dy, uint8_t seq,
                             uint8_t* out, size_t outCapacity)
{
    uint8_t payload[8];
    putI32Le(payload, dx);
    putI32Le(payload + 4, dy);
    return buildFrame(frame_type::kMove, seq, payload, sizeof(payload), out, outCapacity);
}

// WHEEL(0x03): delta i32。
inline size_t buildWheelFrame(int32_t delta, uint8_t seq,
                              uint8_t* out, size_t outCapacity)
{
    uint8_t payload[4];
    putI32Le(payload, delta);
    return buildFrame(frame_type::kWheel, seq, payload, sizeof(payload), out, outCapacity);
}

// MODE_SET(0x11): mode u8 (0=passthrough, 1=debug_control)。
inline size_t buildModeFrame(uint8_t mode, uint8_t seq,
                             uint8_t* out, size_t outCapacity)
{
    return buildFrame(frame_type::kModeSet, seq, &mode, 1, out, outCapacity);
}

// QUERY(0x0A): query_id u8。响应仍然是 ASCII 文本行, 设备不回二进制响应帧。
inline size_t buildQueryFrame(uint8_t queryId, uint8_t seq,
                              uint8_t* out, size_t outCapacity)
{
    return buildFrame(frame_type::kQuery, seq, &queryId, 1, out, outCapacity);
}

// ── 官方文档给出的帧示例 ─────────────────────────────────────────────────
// 钉住"我们的 CRC 与字段布局跟官方一致"。测试里逐字节比对。
// 切换 debug_control: .mode(1) 且 seq=0x07
constexpr uint8_t kDocModeFrame[] = { 0x5A, 0xA5, 0x11, 0x01, 0x07, 0x01, 0x76 };
// INPUT 帧: dx=100, dy=-50, wheel=0, buttons=0, flags=0, seq=0x2A
constexpr uint8_t kDocInputFrame[] = { 0x5A, 0xA5, 0x01, 0x07, 0x2A,
                                       0x64, 0x00, 0xCE, 0xFF, 0x00, 0x00, 0x00, 0x9D };
// 查询版本: Q<x> 0x0A, query_id=0x00, seq=0x08
constexpr uint8_t kDocQueryFrame[] = { 0x5A, 0xA5, 0x0A, 0x01, 0x08, 0x00, 0x5F };

// ── 鼠标按键编号 ──────────────────────────────────────────────────────────
// 文本命令用 1 基(1..5); 二进制 BUTTON 帧是 0 基, 别混。
inline const char* mouseButtonName(int button)
{
    switch (button)
    {
    case 1: return "left";
    case 2: return "right";
    case 3: return "middle";
    case 4: return "side1";
    case 5: return "side2";
    default: return nullptr;
    }
}

// 屏蔽物理鼠标按键的命令名后缀: .lock_ml / .lock_mr / .lock_mm / .lock_ms1 / .lock_ms2
inline const char* mouseLockSuffix(int button)
{
    switch (button)
    {
    case 1: return "ml";
    case 2: return "mr";
    case 3: return "mm";
    case 4: return "ms1";
    case 5: return "ms2";
    default: return nullptr;
    }
}

// ── 键码 ──────────────────────────────────────────────────────────────────
// modifier 占据 HID keycode 0xE0..0xE7 = 224..231。
constexpr int kModifierBase = 224;
constexpr int kModifierCount = 8;

// 修饰键 bitmask(bit0=LCtrl .. bit7=RGui) 展开成 keycode 列表。
// 顺序从低位到高位, 释放时反序即可还原。
inline std::vector<int> modifierKeys(int mask)
{
    std::vector<int> keys;
    for (int bit = 0; bit < kModifierCount; ++bit)
        if (mask & (1 << bit)) keys.push_back(kModifierBase + bit);
    return keys;
}

inline bool isValidKeyCode(int hid)
{
    return hid > 0 && hid < 256;
}

// ── 文本命令 ──────────────────────────────────────────────────────────────
// 统一在这里拼, 免得驱动里到处散落字符串拼接、也方便单测钉住格式。
// 注意: 参数一律走十进制, 而设备对【纯数字参数始终按 HID keycode 解析】。

inline std::string textCommand(const std::string& body) { return "." + body; }

inline std::string modeCommand(int mode) { return ".mode(" + std::to_string(mode) + ")"; }
// .baud() 查询当前【已生效】速率; .baud(rate) 请求切速。切速的响应在【原速率】上
// 发出, 形如 "1000000 switching", 设备确认后约 0.5 秒才真正切过去。
inline std::string baudQueryCommand() { return ".baud()"; }
inline std::string baudCommand(unsigned int rate)
{
    return ".baud(" + std::to_string(rate) + ")";
}
// A serial bridge can echo a command or insert an empty line before the reply.
class ReplyLine {
public:
    bool feed(char byte, const std::string& command, std::string& response) {
        if (byte == '\n') {
            const bool valid = !invalid_ && !line_.empty() && line_ != command;
            if (valid) response = line_;
            line_.clear();
            invalid_ = false;
            return valid;
        }
        if (byte == '\r') return false;
        if (byte < 32 || byte > 126 || line_.size() >= kMaxResponseBytes) invalid_ = true;
        else if (!invalid_) line_.push_back(byte);
        return false;
    }
private:
    std::string line_;
    bool invalid_ = false;
};

inline bool matchesVersionInfo(const std::string& info, const std::string& version) {
    std::istringstream fields(info);
    std::string field;
    bool product = false, matchesVersion = false;
    while (fields >> field) {
        if (field == "product=P&A") product = true;
        if (field == "version=" + version) matchesVersion = true;
    }
    return product && matchesVersion;
}

inline std::string versionCommand() { return ".version()"; }
inline std::string infoCommand() { return ".info()"; }
inline std::string statusCommand() { return ".status()"; }
inline std::string buttonsQueryCommand() { return ".btns()"; }
inline std::string keysQueryCommand() { return ".keys()"; }
inline std::string kbdInitCommand() { return ".kbd_init()"; }
inline std::string unlockAllCommand() { return ".unlock_all()"; }
inline std::string releaseCommand(int ms) { return ".release(" + std::to_string(ms) + ")"; }

// .buttons(0) —— 一次清掉全部五个鼠标按键的注入状态。
inline std::string buttonsCommand(int mask) { return ".buttons(" + std::to_string(mask) + ")"; }

inline std::string moveTextCommand(int32_t dx, int32_t dy)
{
    return ".move(" + std::to_string(dx) + "," + std::to_string(dy) + ")";
}

inline std::string wheelTextCommand(int32_t delta)
{
    return ".wheel(" + std::to_string(delta) + ")";
}

// .left(1) / .left(0) ... 单键注入, 不触碰其他按键状态。
inline std::string mouseButtonCommand(int button, bool down)
{
    const char* name = mouseButtonName(button);
    if (name == nullptr) return {};
    return std::string(".") + name + (down ? "(1)" : "(0)");
}

// .lock_mx(1) / .lock_my(1) —— 屏蔽物理鼠标 X/Y 轴(只影响物理输入, 不影响注入)。
inline std::string lockAxisCommand(int axis, bool enabled)
{
    if (axis != 0 && axis != 1) return {};
    return std::string(".lock_m") + (axis == 0 ? "x" : "y") + (enabled ? "(1)" : "(0)");
}

// .lock_ml(1) ... —— 屏蔽物理鼠标按键。
inline std::string lockMouseButtonCommand(int button, bool enabled)
{
    const char* suffix = mouseLockSuffix(button);
    if (suffix == nullptr) return {};
    return std::string(".lock_") + suffix + (enabled ? "(1)" : "(0)");
}

// .down(4) / .up(4) —— 按下/释放一个键, keycode 或别名都行; 这里统一用 keycode。
inline std::string keyCommand(int hid, bool down)
{
    if (!isValidKeyCode(hid)) return {};
    return std::string(down ? ".down(" : ".up(") + std::to_string(hid) + ")";
}

// .disable(4,1) —— 屏蔽/恢复某个物理键。别名 .mask() 语义相同。
inline std::string disableKeyCommand(int hid, bool enabled)
{
    if (!isValidKeyCode(hid)) return {};
    return ".disable(" + std::to_string(hid) + (enabled ? ",1)" : ",0)");
}

// ── 响应解析 ──────────────────────────────────────────────────────────────
// 文本响应统一是一行 payload(<payload>\r\n), 没有提示符也没有多余空格。
// 错误一律以 "ERR" 开头。
inline bool isErrorResponse(const std::string& line)
{
    return line.size() >= 3 && line[0] == 'E' && line[1] == 'R' && line[2] == 'R';
}

inline bool isDebugControl(const std::string& line) { return line == "debug_control"; }
inline bool isPassthrough(const std::string& line) { return line == "passthrough"; }

// ── .baud() / .baud(rate) 的响应 ──────────────────────────────────────────
// 查询:  "115200"            —— 当前已生效速率, 不带 switching
// 切速:  "1000000 switching" —— 已接受, 约 0.5 秒后生效(此响应仍在原速率上发出)
//
// 两个关键口径:
//   · 正在等待切换时 .baud() 仍回【原速率】—— 所以"查询回目标速率"才等于切换完成;
//   · 只认六档里的值。回一个我们不认识的数字(或 "bss" 这类残帧)宁可判为解析失败,
//     也不要拿它去改主机侧速率 —— 主客速率一错, 后面每条命令都是乱码。
struct BaudResponse
{
    unsigned int rate = 0;
    bool switching = false;
};

inline bool parseBaudResponse(const std::string& line, BaudResponse& out)
{
    if (isErrorResponse(line)) return false;
    size_t i = 0;
    while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
    const size_t digitsStart = i;
    while (i < line.size() && line[i] >= '0' && line[i] <= '9') ++i;
    if (i == digitsStart) return false;
    unsigned long long value = 0;
    for (size_t j = digitsStart; j < i; ++j)
    {
        value = value * 10ull + static_cast<unsigned long long>(line[j] - '0');
        if (value > 0xFFFFFFFFull) return false;
    }
    const std::string rest = line.substr(i);
    if (rest.empty())
        out.switching = false;
    else if (rest == " switching")
        out.switching = true;
    else
        return false;  // 尾巴上有别的东西 -> 不是正常响应
    if (value == 0 || !isSupportedBaud(static_cast<unsigned int>(value))) return false;
    out.rate = static_cast<unsigned int>(value);
    return true;
}

// 裸值响应(如 .btns() -> "13")。成功且是纯十进制整数才返回 true。
//
// 值域是 int: 本驱动解析的裸值都落在这里 —— .btns() 是 5 位掩码(0..31),
// .keys() 的 valid/mods/rollover 与 keycode 更小。
// 注意 .gbtns() 回的是 32 位【无符号】按钮掩码(官方示例 2147483653), 超出 int,
// 所以那个查询不能复用本函数 —— 将来要接手柄就得另写一个 u32 版本, 而不是
// 在这里放宽范围把"越界"悄悄吃掉。
inline bool parseBareInt(const std::string& line, int& out)
{
    if (isErrorResponse(line) || line.empty()) return false;
    size_t i = (line[0] == '-') ? 1 : 0;
    if (i >= line.size()) return false;
    for (size_t j = i; j < line.size(); ++j)
        if (line[j] < '0' || line[j] > '9') return false;
    try
    {
        out = std::stoi(line);
    }
    catch (...)
    {
        return false;
    }
    return true;
}

// key=value 响应(如 .info() / .status())拆成字段表。
// 官方要求按字段名读、忽略未知字段、不依赖顺序 —— 所以这里只做通用拆分。
struct KeyValue
{
    std::string key;
    std::string value;
};

inline std::vector<KeyValue> parseKeyValues(const std::string& line)
{
    std::vector<KeyValue> out;
    size_t i = 0;
    while (i < line.size())
    {
        while (i < line.size() && (line[i] == ' ' || line[i] == '\t')) ++i;
        if (i >= line.size()) break;
        size_t start = i;
        while (i < line.size() && line[i] != ' ' && line[i] != '\t') ++i;
        const std::string token = line.substr(start, i - start);
        const size_t eq = token.find('=');
        if (eq == std::string::npos || eq == 0) continue;  // 无名/无值的 token 直接忽略
        KeyValue kv;
        kv.key = token.substr(0, eq);
        kv.value = token.substr(eq + 1);
        out.push_back(std::move(kv));
    }
    return out;
}

inline bool keyValueLookup(const std::vector<KeyValue>& fields, const std::string& key,
                           std::string& value)
{
    for (const auto& field : fields)
        if (field.key == key) { value = field.value; return true; }
    return false;
}

// .keys() 的物理键盘快照。
//
//   keys valid=1 mods=33 rollover=0 keys=[4,5,0,40,0,0]
//
// valid=1 表示快照可用; rollover=1 表示设备报了 error usage 或物理状态超出
// 六项兼容容量 —— 此时 keys 只是残缺投影, 【不能】拿它断定某个键没按下。
// keys 数组本身只是前 6 个 keycode 的兼容投影, modifier 只体现在 mods。
struct KeySnapshot
{
    bool valid = false;
    int mods = 0;
    bool rollover = false;
    int keys[6] = { 0, 0, 0, 0, 0, 0 };
    int keyCount = 0;  // 实际解析到的数组元素个数(便于忽略多余的保留项)
};

inline bool parseKeySnapshot(const std::string& line, KeySnapshot& out)
{
    if (isErrorResponse(line)) return false;
    const auto fields = parseKeyValues(line);
    if (fields.empty()) return false;

    std::string value;
    bool sawValid = false;
    if (keyValueLookup(fields, "valid", value))
    {
        int parsed = 0;
        if (!parseBareInt(value, parsed)) return false;
        out.valid = parsed != 0;
        sawValid = true;
    }
    if (keyValueLookup(fields, "mods", value))
    {
        int parsed = 0;
        if (!parseBareInt(value, parsed)) return false;
        out.mods = parsed;
    }
    if (keyValueLookup(fields, "rollover", value))
    {
        int parsed = 0;
        if (!parseBareInt(value, parsed)) return false;
        out.rollover = parsed != 0;
    }
    if (keyValueLookup(fields, "keys", value))
    {
        // keys=[4,5,0,40,0,0] —— 去掉方括号后按逗号切。
        if (value.size() >= 2 && value.front() == '[' && value.back() == ']')
        {
            const std::string body = value.substr(1, value.size() - 2);
            size_t i = 0;
            int count = 0;
            while (i <= body.size() && count < 6)
            {
                const size_t comma = body.find(',', i);
                const std::string item = body.substr(
                    i, comma == std::string::npos ? std::string::npos : comma - i);
                if (!item.empty())
                {
                    int parsed = 0;
                    if (!parseBareInt(item, parsed)) return false;
                    out.keys[count++] = parsed;
                }
                if (comma == std::string::npos) break;
                i = comma + 1;
            }
            out.keyCount = count;
        }
    }
    // valid 字段是判断快照能不能用的前提; 缺了就当作不可用, 而不是乐观地当真。
    if (!sawValid) out.valid = false;
    return true;
}

// 把快照铺进 256 槽的按键表: 低位 modifier 走 mods 位图, 其余按 keycode 落位。
inline void applyKeySnapshot(const KeySnapshot& snapshot, bool (&physicalKeys)[256],
                             int& mods, bool& usable)
{
    for (int k = 0; k < 256; ++k) physicalKeys[k] = false;
    if (!snapshot.valid || snapshot.rollover)
    {
        usable = false;
        mods = 0;
        return;
    }
    for (int i = 0; i < snapshot.keyCount; ++i)
    {
        const int code = snapshot.keys[i];
        if (isValidKeyCode(code)) physicalKeys[code] = true;
    }
    mods = snapshot.mods;
    usable = true;
}

} // namespace mouse_driver::pna_protocol
