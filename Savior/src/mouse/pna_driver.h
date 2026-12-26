#pragma once
// P&A PRO (P&A 型号 2.0) 串口控制后端。
//
// 硬件形态: P&A PRO 串在电脑与 USB HID 外设之间做【透明透传】——电脑识别到的
// 仍然是那台真实鼠标/键盘/手柄。控制通道是设备上独立的一个串口(沁恒 CH347,
// Windows 需要装 CH347 官方驱动), 用它发 P&A Native Command 或 Compact Binary
// Frame 来注入输入。
//
// 与本项目其他串口后端的三个关键差异:
//
//   1. 控制前必须进 debug_control。设备默认处于 passthrough, 此时控制命令一律
//      被拒(ERR app=-10)。所以 open() 里会先发 .mode(1) 并确认回 "debug_control",
//      拿不到就判为打不开 —— 而不是"连上了但按不动"。
//   2. 控制命令成功时【保持静默】。成功没有 ACK 可等, 所以 send() 的返回值只表示
//      "字节完整写进了串口", 不表示设备执行成功。失败仍会回 ERR。
//   3. 物理输入【不会主动上报】。Ferrum 那类固件会推按键状态回调, P&A PRO 只能
//      查询(.btns() / .keys()), 因此本驱动自带一个轮询线程把物理状态搬进缓存,
//      让 physicalButtonPressed/physicalKeyPressed 对调用方仍然是非阻塞的。
//
// 连接不是"按配置速率打开串口"这么简单, 而是官方的两步握手:
//
//   ① 先按设备上电默认的 115200 建链 —— 切速不跨设备重启保存, 所以设备刚上电
//      一定在 115200。按别的速率直接打开只会收到乱码。
//   ② 目标速率不是 115200 时, 发 .baud(rate) 拿 "… switching" 确认, 等约 0.5 秒
//      设备切过去, 再把主机侧 DCB 同步到新速率, 最后用 .version() 做一次有效通信
//      来确认(乱码/残帧不算确认)。15 秒内没有成功通信设备会自动回退到 115200。
//
// 少了第 ②步, 界面上选 1M/8M 就永远握手失败 —— 那才是"设备明明支持却连不上"。
//
// DTR 与 RTS 必须保持低电平(官方建议), 否则可能拿不到稳定连接。

#include "mouse_driver.h"
#include "pna_protocol.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <windows.h>

namespace mouse_driver
{

class PnaDriver final : public IDriver
{
public:
    PnaDriver(const std::string& port, unsigned int baud);
    ~PnaDriver() override;

    const char* name() const override { return kBackendPna; }

    // 全量声明: 鼠标(位移/五键/滚轮) + 键盘注入 + 真实键盘逐键屏蔽 + 物理回读。
    // 键盘屏蔽走 .disable(key,1), 自动急停靠它冻结按住的移动键。
    uint32_t capabilities() const override
    {
        return kCapMove | kCapButtonLeft | kCapButtonRight | kCapButtonMiddle |
               kCapButtonSide | kCapWheel | kCapKeyboard | kCapKeyboardMask |
               kCapPhysicalRead;
    }

    bool isOpen() const override { return open_.load(); }
    std::string lastError() const override;

    bool move(int dx, int dy) override;
    bool wheel(int delta) override;
    bool button(int b, bool down) override;
    bool leftDown() override   { return send(pna_protocol::mouseButtonCommand(1, true)); }
    bool leftUp() override     { return send(pna_protocol::mouseButtonCommand(1, false)); }
    bool rightDown() override  { return send(pna_protocol::mouseButtonCommand(2, true)); }
    bool rightUp() override    { return send(pna_protocol::mouseButtonCommand(2, false)); }
    bool middleDown() override { return send(pna_protocol::mouseButtonCommand(3, true)); }
    bool middleUp() override   { return send(pna_protocol::mouseButtonCommand(3, false)); }

    bool tapKey(int hidKey, int holdMs, int modifiers) override;
    bool keyDown(int hid) override;
    bool keyUp(int hid) override;

    // 自动急停用: 冻结/恢复四个移动键的【物理】输入(A/D/S/W = keycode 4/7/22/26)。
    // durationMs > 0 = 开始屏蔽, <= 0 = 解除。
    bool maskRealKeyboard(int durationMs) override;
    // 屏蔽是设备侧的持久状态, 不会自己过期 —— 必须由调用方显式发 maskRealKeyboard(0)。
    bool keyboardMaskExpires() const override { return false; }

    int physicalButtonPressed(int button) const override;
    int physicalKeyPressed(int hid) const override;
    bool maskPhysicalButton(int button, bool enabled) override;
    bool maskPhysicalKey(int hid, bool enabled) override;
    bool maskPhysicalAxis(int axis, bool enabled) override;

    // 串口写入可能被 USB 桥阻塞(尤其 115200 下), 因此不要在瞄准线程上直发。
    bool directSend() const override { return false; }

    // ── 诊断 (界面/日志用) ───────────────────────────────────────────────
    // 握手时 .version() 的原始响应(官方示例 "v1.0")。它同时是身份闸门的结果:
    // 能读到值就说明串口上确实按 P&A 协议应答了一台设备。
    std::string firmwareVersion() const;

    // 本次会话【实际生效】的链路速率。它是 .baud() 握手的结果, 不是配置值 ——
    // 界面上显示这个才能区分"配置里选了 8M"和"设备真的切到 8M 了"。
    unsigned int linkBaudrate() const { return activeBaud_.load(); }

private:
    // 串口收发
    bool writeRaw(const void* data, size_t size);
    bool send(const std::string& command);                 // 控制命令: 只发不等
    bool query(const std::string& command, std::string& response, int timeoutMs);
    void pollLoop();
    void refreshSafeRelease(std::chrono::steady_clock::time_point now);
    void noteError(const std::string& text);
    void noteRuntimeFailure(const std::string& response);

    // ── 建链与切速 ────────────────────────────────────────────────────────
    // openPort 只做 Windows 侧的打开与 DCB/超时配置; 协议层的握手在 connectAt。
    bool openPort(unsigned int rate, std::string& error);
    void closePort();
    // .version() 探针的结果。分开枚举是为了给出可执行的失败原因 —— "没有响应"
    // 与"有响应但不是 P&A"指向完全不同的排查方向(端口/速率 vs 选错了串口)。
    enum class VersionProbe { kOk, kNoResponse, kRejected, kNotPna };
    VersionProbe probeVersion(int timeoutMs, std::string& version);
    bool connectAt(unsigned int rate, int versionTimeoutMs, std::string& error);
    // 只改 BaudRate(其余 DCB 字段与超时保持 openPort 时定下的值) + 清缓冲。
    bool applyHostBaud(unsigned int rate, std::string& error);
    // 官方切速握手: .baud(rate) → "rate switching" → 等 0.5s → 主机同步 → .version() 确认。
    bool switchBaudRate(unsigned int desired, std::string& error);
    std::string portPath() const;

    // 自动急停的屏蔽与逐键屏蔽的公共实现。两者都必须在持有 maskMutex_ 时调用,
    // 因此拆成"已加锁"版本而不是层层嵌套调用 —— 否则 maskMutex_ 会自死锁。
    bool enableMovementKeysLocked();
    bool releaseMovementKeysLocked();

    // Compact Binary 的 seq 只是调用方自定义标签: 设备不回显、不能用于响应关联,
    // 所以随便递增即可(官方明确说别拿它做去重/确认)。
    uint8_t nextSeq() { return static_cast<uint8_t>(seq_.fetch_add(1) & 0xFFu); }

    HANDLE serial_ = INVALID_HANDLE_VALUE;
    bool overlapped_ = false;
    // 原始端口名(如 "COM7")。每次打开都要拼 "\\.\" 前缀, 而切速时会重开端口。
    std::string port_;

    std::atomic<bool> open_{ false };
    std::atomic<bool> stop_{ false };

    // 配置要求的目标速率与本会话实际生效的速率。两者不同时 open() 会走切速握手,
    // 拿不到确认就判定"打不开" —— 不静默降级到别的档位(用户选高速档是为了回读
    // 抖动, 悄悄按 115200 连上比连不上更难查)。
    unsigned int desiredBaud_ = pna_protocol::kBaudDefault;
    std::atomic<unsigned int> activeBaud_{ 0 };

    std::mutex writeMutex_;   // 串行化整帧/整行写入(热路径位移 + 查询共用一条链路)
    std::mutex queryMutex_;   // 查询/响应对必须独占, 否则会把别人的响应读走
    std::thread poller_;

    std::string error_;
    mutable std::mutex errorMutex_;
    mutable std::mutex infoMutex_;
    std::string version_;

    // 物理输入缓存(轮询线程写, 其他线程读)。
    std::atomic<int> buttons_{ -1 };           // 5 位 bitmask, -1 = 还没读到
    std::atomic<bool> keysReady_{ false };     // 一次有效快照都没拿到
    std::atomic<bool> keysRollover_{ false };  // 最后一次快照投影不完整
    std::atomic<int> keyMods_{ 0 };
    std::array<std::atomic<bool>, 256> physicalKeys_{};

    // 本驱动下发的屏蔽, 析构时负责收回。
    //
    // ★ 这三张表 + movementKeysMasked_ 会被两条互不相干的路径并发写:
    //   · hotkey_blocking 的逐键屏蔽(持 inputDeviceMutex)
    //   · 自动急停的 maskRealKeyboard(经 MouseThread, 持的是 input_method_mutex)
    //   两个锁不是同一把, 所以驱动自己必须再加一层 maskMutex_, 否则这些普通
    //   数组会出现撕裂读/丢更新。
    std::mutex maskMutex_;
    std::array<bool, 6> ownedButtonMasks_{};
    std::array<bool, 2> ownedAxisMasks_{};
    std::array<bool, 256> ownedKeyMasks_{};
    std::array<bool, 4> movementKeysMasked_{};
    bool movementMaskUncertain_ = false;

    // 注入中的键盘按键: 析构时用 .kbd_init() 一起清掉。
    std::atomic<bool> typedAnything_{ false };

    std::chrono::steady_clock::time_point lastReleaseRefresh_{};
    std::atomic<uint32_t> seq_{ 0 };
};

} // namespace mouse_driver
