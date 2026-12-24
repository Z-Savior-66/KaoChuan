/**
 * @file    janus_driver.h
 * @brief   Janus 开发板的后端驱动（IDriver 实现）
 *
 * ============================================================================
 * 为什么是独立 IDriver，而不是 OwningDriver<Wrapper>
 * ============================================================================
 * 项目里 MAKCU / MAKCUNEW / KMBOXNET 走的是 `OwningDriver<Wrapper>` 模式，
 * 但那个模板只转发 17 个方法 —— `maskPhysicalAxis`、`maskPhysicalButton`、
 * `maskPhysicalKey`、`keyDown/keyUp`、`keyboardMaskExpires`、
 * `physicalKeyPressed` **都不在转发清单里**，会静默回落到 IDriver 的默认实现
 * （返回 false / -1）。也就是说走那条路的话，**轴屏蔽会被无声吞掉**。
 *
 * 所以 Janus 照 **Ferrum / CPBOX / DHZBOX / CAT** 的模式：独立实现 IDriver，
 * 自己持有连接对象。全部方法直达，没有中间层。
 *
 * ============================================================================
 * 能力
 * ============================================================================
 * 9 个能力位全声明（与固件 RESP_VERSION 的 caps 一致）：
 *   kCapMove / Left / Right / Middle / Side / Wheel / Keyboard /
 *   PhysicalRead / KeyboardMask
 */

#pragma once

#include <array>
#include <memory>
#include <string>

#include "mouse_driver.h"
#include "janus/janus_connection.h"

namespace mouse_driver
{

class JanusDriver;      /* 前向声明：applyBoardSettings() 的签名要用到它 */

/**
 * @brief 板子侧的一组运行参数（对应固件的 CMD_SET_* 那几条）
 *
 * 为什么单独抽一个结构：这些参数**存在上位机的配置里**（config.ini / 界面），
 * 连接时要**主动下发**给板子 —— 这就是"透传/8K 的调度"：
 * 板子本身不记界面上的设置（除非显式"存进板子"写 Flash），
 * 所以每次连上都要把期望状态推一遍，否则板子可能停在默认值或上次的旧值。
 */
struct JanusBoardSettings
{
    unsigned pass_mode      = 0u;    /* 0 键鼠都传 / 1 只键盘 / 2 只鼠标 / 3 都不传 */
    unsigned rate           = 3u;    /* 0=1K 1=2K 2=4K 3=8K */
    unsigned smooth         = 0u;    /* 1 = 开启轨迹细分 */
    unsigned smooth_steps   = 4u;    /* 细分步数 1..16 */
    unsigned smooth_maxstep = 8u;    /* 细分时单周期单轴最大步长 */
    unsigned inject_timeout = 500u;  /* 断连保护（ms），0 = 关闭 */
    unsigned kbd_hold       = 2000u; /* 注入键盘卡键保护（ms），0 = 关闭 */
    bool     identity_clone = true; /* Clone by default, matching firmware and application settings. */

    /* 工作模式：0 = 性能模式（8K 合并，注入延迟最低，描述符可改写）
     *           1 = 透传模式（描述符保真：端点/间隔/序列号不动，输出节奏跟随真设备；
     *                        模板不带键盘接口时**不补**，于是键盘不可用）
     * ★ 切换会改描述符 → 被控机重新枚举（约 20ms 断流）→ **只能在游戏外切**。 */
    unsigned mode = 0u;
    janus::GamepadConfig gamepad=janus::defaultGamepad();
};

/**
 * @brief 把一组板子参数下发给已连接的 Janus 板
 * @return 每条命令收到 ACK 才返回 true；首次失败立即停止并可返回失败命令码。
 *
 * @note 只负责"发命令"，不负责重连。**改上报率/身份会触发板子侧的 USB 软重连**
 *       （约 20ms 忙等 + 被控机重新枚举），所以应当在"连接时 / 用户点应用"时调，
 *       不要放进瞄准路径。
 */
bool applyBoardSettings(JanusDriver& driver, const JanusBoardSettings& s,
                        uint8_t* failedCommand = nullptr);

class JanusDriver final : public IDriver
{
public:
    // Verify a real version reply before exposing a usable endpoint or applying settings.
    // The injectable transport also allows handshake failure regression without hardware.
    static std::unique_ptr<JanusDriver> openVerified(
        std::unique_ptr<janus::JanusConnection> conn, bool udp, const std::string& error = {});
    /* ---- 构造：网口 / 串口 ---- */

    /**
     * @brief 走网口连接板子
     * @param ip   板子 IP（固件默认 192.168.7.2）
     * @param port 板子端口（固件默认 17890）
     */
    static std::unique_ptr<JanusDriver> openUdp(const std::string& ip, unsigned port);

    /**
     * @brief 走串口连接板子（CH346C 的某个 COM 口）
     * @note  自动匹配当前波特率，再切换并验证所选目标值；CH346 两路需同值。
     */
    static std::unique_ptr<JanusDriver> openSerial(const std::string& port, unsigned baud);
    unsigned serialBaud() const noexcept { return serialBaud_; }
    unsigned detectedSerialBaud() const noexcept { return detectedSerialBaud_; }
    const std::string& serialFallbackMessage() const noexcept { return serialFallbackMessage_; }
    int usbOutputState() const noexcept { return usbOutputState_.load(); }
    unsigned firmwareApi() const noexcept { return firmwareApi_; }
    void refreshUsbOutputState(int timeoutMs);
    void invalidateInput();

    /** 直接用现成连接构造（测试/复用） */
    explicit JanusDriver(std::unique_ptr<janus::JanusConnection> conn, bool udp);
    ~JanusDriver() override;

    /* ---- IDriver ---- */

    const char* name() const override { return "JANUS"; }

    uint32_t capabilities() const override
    {
        return kCapMove | kCapButtonLeft | kCapButtonRight | kCapButtonMiddle |
               kCapButtonSide | kCapWheel | kCapKeyboard | kCapPhysicalRead |
               kCapKeyboardMask;
    }

    bool isOpen() const override;
    std::string lastError() const override;

    bool move(int dx, int dy) override;

    bool leftDown() override;
    bool leftUp() override;
    bool rightDown() override;
    bool rightUp() override;
    bool middleDown() override;
    bool middleUp() override;
    bool button(int b, bool down) override;

    bool wheel(int delta) override;

    bool tapKey(int hidKey, int holdMs, int mod) override;
    bool keyDown(int hidKey) override;
    bool keyUp(int hidKey) override;

    /** 屏蔽真实键盘；durationMs <= 0 表示立即解除。到期由**固件内定时器**负责。 */
    bool maskRealKeyboard(int durationMs) override;
    /** 固件的屏蔽有固件侧时效，到期自动解除 → true */
    bool keyboardMaskExpires() const override { return true; }

    /** 真实鼠标按键（未过滤）—— 只读本地缓存，零 I/O
     *  @return 1 按下 / 0 没按下 / **-1 未知**（推送缓存尚未生效或已因断连作废） */
    int physicalButtonPressed(int button) const override;
    /** 真实键盘按键（含修饰键 224..231）—— 只读本地缓存
     *  @return 1 按下 / 0 没按下 / **-1 未知** */
    int physicalKeyPressed(int hidKey) const override;

    bool maskPhysicalButton(int button, bool enabled) override;
    bool maskPhysicalKey(int hidKey, bool enabled) override;
    bool maskPhysicalAxis(int axis, bool enabled) override;

    /** 清空注入位移队列。已经发出的撤不回 —— 与项目的语义一致。 */
    void cancelMove() override;

    /**
     * @brief 是否"直发"（不经过项目侧的队列/平滑层）
     *
     * 按传输类型分开决定，理由是实测的阻塞特性不同：
     *
     * · **网口（UDP）→ true**
     *   sendto 是纯非阻塞的，不会卡住瞄准线程。而且固件侧本来就支持
     *   自带的轨迹细分（默认关闭），不需要项目层再排一次队。
     *
     * · **串口 → false**
     *   WriteFile 到 USB 串口桥在**极端情况**下会阻塞（设备被拔掉、
     *   驱动缓冲区满），最坏能等满写超时。这和 Ferrum 采取同一条策略：
     *   "Serial writes can block on the USB bridge. Keep that wait off
     *    the aim thread."（见 ferrum_driver.h 原注释）
     */
    bool directSend() const override { return udp_; }

    /* ---- Janus 专有（不属于 IDriver，供 UI/诊断用） ---- */

    /** 键盘卡键保护时长（0 = 关闭）。固件侧超时自动释放注入的键。 */
    bool setKbdHold(unsigned ms);

    /** 透传模式：0 键鼠都传 / 1 只键盘 / 2 只鼠标 / 3 都不传 */
    /**
     * @brief 发一条"需要回执"的设置类命令
     * @return true = 板子回了 ACK；false = 超时或收到 NAK（例如**老固件不认识这条命令**）
     *
     * ★ 为什么设置类命令要回执：这些命令默认是"发出去就算成功"（瞄准路径要的语义），
     *   于是对**老固件**下发新命令时（例如它还不认识 CMD_SET_MODE），
     *   板子收下后**静默忽略**，而上位机以为设置生效了 —— 两边不一致且没有任何提示。
     *   设置是**低频、用户显式动作**，多花一个来回（约 1~3ms）换"确定生效"是划算的。
     */
    bool sendSettingWithAck(const std::vector<uint8_t>& frame, unsigned timeoutMs = 300);

    bool setPassMode(unsigned mode);

    /** 工作模式：0 性能 / 1 透传（kModePerf / kModePassthrough）。
     *  ★ 板子会重建克隆并软重连（被控机重新枚举），所以只能在游戏外调。 */
    bool setMode(unsigned mode);
    bool setGamepad(const janus::GamepadConfig& config);
    bool queryGamepad(janus::GamepadConfig& config);

    /* ---- ★ 诊断（只读查询，不改变板子状态）---- */

    /** 板子 API 版本与当前模式；失败返回 false（老固件可能不支持） */
    bool queryApiVersion(janus::ApiInfo& out, unsigned timeoutMs = 400);
    bool queryNetwork(janus::NetworkConfig& out, unsigned timeoutMs = 500);
    enum class NetworkWrite { Acknowledged, Rejected, Unconfirmed };
    NetworkWrite setNetwork(const janus::NetworkConfig& config);
    bool usesUdp() const { return udp_; }
    void markEndpointStale() { endpointStale_.store(true, std::memory_order_release); }
    bool endpointStale() const { return endpointStale_.load(std::memory_order_acquire); }
    /** 五个鼠标按键的状态来源（真实/注入/两者）—— 排查"这个键是谁按的" */
    bool queryButtonSources(janus::InputSource out[5], unsigned timeoutMs = 400);
    /** 单个 HID 键的状态来源 */
    bool queryKeySource(unsigned hidKey, janus::InputSource& out, unsigned timeoutMs = 400);
    /** 被拒命令的记录（诊断卡键/屏蔽没生效这类问题） */
    bool queryRejects(janus::RejectRecord out[8], unsigned char& count, unsigned timeoutMs = 400);

    /* ---- ★ 玩法型命令（对齐参考实现的能力面）---- */

    /** 连点调度：count 次点击，每次按住 holdMs、间隔 gapMs */
    bool clickScheduled(unsigned button, unsigned count, unsigned holdMs, unsigned gapMs);
    /** 连发：每 periodMs 翻转一次（0 = 关闭） */
    bool turbo(unsigned button, unsigned periodMs);
    /** 静默点击：移出去 → 点一下 → 移回原位 */
    bool silentClick(int dx, int dy, unsigned button, unsigned holdMs);
    /** 多键组合：action 0 按下 / 1 释放 / 2 点按 */
    bool keyMulti(const unsigned char* hidKeys, unsigned n, unsigned mod, unsigned action);
    /** 整帧原始鼠标：按键绝对态 + 位移直达（pan/tilt 视报表布局而定） */
    bool mouseRawFrame(unsigned buttons, int x, int y, int wheel, int pan, int tilt);
    // NET bridge: confirmed legacy primitives also work on firmware with the
    // historical raw-frame length bug. Keep our absolute-button cache in sync.
    bool mouseFrameAcknowledged(unsigned buttons, int x, int y, int wheel);
    /** HID 上报率：0=1K 1=2K 2=4K 3=8K */
    bool setRate(unsigned rate);
    /** 断连保护时长（毫秒）；0 = 关闭 */
    bool setInjectTimeout(unsigned ms);
    /** 轨迹细分：on=false 时等价于"直达" */
    bool setSmooth(bool on, unsigned steps, unsigned maxstep);
    /** 设备身份：false = 用固件自带 ID / true = 克隆真设备 */
    bool setIdentityClone(bool on);
    /** 停火：清注入 + 释放注入键/按键（要求应答，不做成 fire-and-forget） */
    bool panicNow();
    /** 把当前参数写入板子 Flash */
    bool saveConfig();

    /** 强制重订阅按键推送（板子重启后需要） */
    bool resubscribe();

    /** 会话连接对象（诊断界面取统计用） */
    janus::JanusConnection* connection() const { return conn_.get(); }

    /** 板子最近上报的故障码（0 = 正常）。无 I/O，可在 UI 线程直接调。 */
    unsigned boardFaultCode() const
    {
        return conn_ ? static_cast<unsigned>(conn_->boardFault()) : 0u;
    }

private:
    unsigned serialBaud_ = 0;
    std::string serialFallbackMessage_;
    std::atomic<int> usbOutputState_{-1};
    unsigned firmwareApi_ = 0;
    unsigned detectedSerialBaud_ = 0;
    bool sendMove(int dx, int dy, bool raw);
    bool setButtonBit(int bit, bool down);

    std::unique_ptr<janus::JanusConnection> conn_;
    bool        udp_ = false;
    std::atomic<bool> endpointStale_{false};
    std::string error_;

    /** 当前注入按键掩码（因为我们发的是绝对态，得自己维护） */
    uint8_t injMask_ = 0;
    std::mutex buttonMutex_;
    uint64_t injectionEpoch_ = 0;

    /* ── 本会话**我们下发过**的屏蔽 ────────────────────────────────────────
     * 屏蔽是设备侧的持久状态。固件的 panic 只清注入、**不动真实输入**，
     * 所以析构时必须把这几张表里记着的屏蔽逐条显式解除，
     * 否则程序退出后用户会遇到"某个键/某个轴永远按不出来"。
     * 与 PNA(ownedButtonMasks_/ownedAxisMasks_/ownedKeyMasks_)、
     * Ferrum、MAKCU 的写法一致。
     * ★ 只在发送**成功**的解除命令后才清位：失败要留给析构再试一次。 */
    std::array<bool, 6>   ownedButtonMasks_{};
    std::array<bool, 2>   ownedAxisMasks_{};
    std::array<bool, 256> ownedKeyMasks_{};
};

} // namespace mouse_driver
