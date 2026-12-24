/**
 * @file    janus_connection.h
 * @brief   Janus 连接层：会话状态 + 异步上报缓存 + 请求应答匹配
 *
 * ============================================================================
 * 这一层解决的核心问题
 * ============================================================================
 *
 * Apotheosis 的架构假设：`IDriver::physicalButtonPressed()` 是**读本地内存**，
 * 零 I/O，被 1ms 热键线程反复调用。
 *
 * 所以本层必须：
 *   · 起一个后台收线程，把板子推上来的 ASYNC_BUTTON / ASYNC_KEY 收进缓存
 *   · 对外暴露的读接口全是 **只读原子变量**，绝不发网络包
 *   · 发送路径加锁但不阻塞（不等待任何应答）
 *
 * 这正好对上固件侧的"推送式回读"设计（见 Janus/firmware/docs/01 架构契约 1.3）。
 *
 * ============================================================================
 * 可测性
 * ============================================================================
 * 构造函数接受任意 ITransport，所以测试可以塞一个**假传输**进来，
 * 人工喂字节、人工触发断连，验证：
 *   · 异步上报正确进缓存
 *   · 请求应答能匹配到（按命令码 + 序号）
 *   · 噪声/分片/CRC 错不会污染状态
 *   · 断连检测按预期生效
 * 不需要板子、不需要网络。
 */

#pragma once

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "janus_proto.h"
#include "janus_transport.h"

namespace janus
{

class JanusConnection
{
public:
    /** 用任意传输构造（测试注入假传输用这个） */
    explicit JanusConnection(TransportPtr transport);
    ~JanusConnection();

    JanusConnection(const JanusConnection&) = delete;
    JanusConnection& operator=(const JanusConnection&) = delete;

    /* ---- 工厂 ---- */

    /** 网口：连板子的 IP:port */
    static std::unique_ptr<JanusConnection> openUdp(const std::string& ip,
                                                    uint16_t port,
                                                    std::string& err);
    /** 串口：连 CH346C 的某个 COM 口 */
    static std::unique_ptr<JanusConnection> openSerial(const std::string& portName,
                                                       unsigned baud,
                                                       std::string& err);
    // Used during serial negotiation, before the connection is shared with callers.
    SerialBaudChange changeSerialBaud(unsigned baud, std::string& error);

    /* ---- 状态 ---- */

    bool isOpen() const;
    const std::string& lastError() const { return lastError_; }
    const char* endpointName() const { return transport_ ? transport_->name() : "(无)"; }
    void invalidateInput() { clearPushCache(); }

    /* ---- 发送：线程安全、直接写入、不等协议应答 ---- */

    bool sendFrame(const std::vector<uint8_t>& frame);
    bool sendFrame(std::span<const uint8_t> frame);
    /** Fast input path: stack frame, no allocator, no protocol reply wait. */
    bool sendCommand(uint8_t cmd, std::span<const uint8_t> payload);

    /**
     * @brief 发一帧并等待指定的应答帧
     * @param cmd       要发的命令码
     * @param ackReq    是否置 ACK 请求位（查询/配置/停火类为 true；瞄准路径绝不走这里）
     * @param payload   命令负载
     * @param expectCmd 期望的应答命令码（kRespAck / kRespVersion / kRespStats …）
     * @param timeoutMs 超时
     * @return 收到**属于本次请求**的应答返回 true
     *
     * ★ 序号由本函数内部统一分配：发送用哪个 SEQ，就只接受哪个 SEQ 的 ACK/NAK。
     *   固件 ACK/NAK 的 payload[0] 就是被应答请求的 SEQ（firmware-002/User/dispatch.c）。
     *   不核对序号的话，一条**陈旧 ACK**（上一次请求的应答）会把新请求"满足"掉 ——
     *   panicNow() 会因此返回假的 true：停火命令根本没被确认，调用方却以为成功了。
     *
     * @warning **只用于查询类命令**（版本、统计、配置）。
     *          绝不能用在瞄准路径上 —— 那会让每条移动命令吃一个往返，
     *          正是我们当初否决 KMBox Net 同步模型的原因。
     */
    bool request(uint8_t cmd, bool ackReq, const std::vector<uint8_t>& payload,
                 uint8_t expectCmd, Frame& reply, int timeoutMs);

    /* ---- 异步上报缓存：主线程只读，零 I/O ---- */

    /** 真实鼠标按键（**未过滤**，即使被屏蔽也读得到） */
    uint8_t realButtonMask() const noexcept { return realMask_.load(std::memory_order_relaxed); }
    /** 注入的鼠标按键 */
    uint8_t injButtonMask() const noexcept { return injMask_.load(std::memory_order_relaxed); }
    int realGamepadPressed(unsigned index) const noexcept {
        if(index>17 || !gamepadPhysicalValid_.load(std::memory_order_acquire))return -1;
        return (gamepadPhysical_.load(std::memory_order_relaxed)>>index)&1u;
    }
    uint64_t injectionEpoch() const noexcept { return injectionEpoch_.load(std::memory_order_acquire); }
    /** 真实键盘修饰键（未过滤） */
    uint8_t realKbdMod() const noexcept { return kbdMod_.load(std::memory_order_relaxed); }
    /** 真实键盘键码；out 至少 6 字节 */
    void realKbdKeys(uint8_t* out) const noexcept;

    /** 最近一次 ASYNC_EVENT 的事件码 / 参数（0 = 还没收到过），仅供诊断 */
    uint8_t lastEvent() const noexcept { return lastEvent_.load(std::memory_order_relaxed); }
    uint8_t lastEventArg() const noexcept { return lastEventArg_.load(std::memory_order_relaxed); }

    /** 板子最近上报的**故障码**（0 = 正常）。
     *  无锁只读，可在 UI/轮询线程里随时调用 —— 不在读的时候做任何 I/O。 */
    uint8_t boardFault() const noexcept { return boardFault_.load(std::memory_order_relaxed); }
    int gamepadLayout() const noexcept {return gamepadLayout_.load(std::memory_order_acquire);}

    /**
     * @brief 开关按键异步上报（CMD_SUB_ASYNC）
     * @note  必须开启 —— 不开的话热键判定永远读不到按下。
     *        订阅瞬间板子会先推一次当前状态。
     */
    bool setAsyncSubscription(bool on);

    /**
     * @brief 推送缓存是否可信（是否至少收到过一次有效的 ASYNC_BUTTON / ASYNC_KEY）
     *
     * ★ 热键与"物理按键回读"的全部判据都建立在这个缓存上。
     *   一次都没收到过（或链路断过、缓存已被清空）时，缓存里的 0 **不代表"没按下"**，
     *   只代表"不知道"。驱动层据此返回 -1（未知），而不是乐观地报 0 ——
     *   报 0 会让热键判据得出错误结论（例如"原触发键已松开，可以下发屏蔽了"）。
     */
    bool pushValid() const noexcept { return pushValid_.load(std::memory_order_relaxed); }

    /* ---- 查询（同步，带超时） ---- */

    bool queryVersion(VersionInfo& out, int timeoutMs = 500);
    bool queryStats(Stats& out, int timeoutMs = 500);

    /* ---- 诊断 ---- */

    struct Diag
    {
        uint64_t txFrames   = 0;
        uint64_t rxFrames   = 0;       /* 解析成功的帧数（resetDiag 后归零） */
        uint64_t crcErrors  = 0;
        uint64_t dropped    = 0;
        uint64_t nakBusy    = 0;
        uint64_t asyncButton = 0;
        uint64_t asyncEvent  = 0;
        uint32_t idleMs      = 0;      /* 距最近一次收到字节的毫秒数 */
        bool     linkUp      = false;  /* 是否收到过 EVT_LINK_UP / 有数据往来 */
    };
    Diag diag() const;

    /** 会话累计计数复位（不改动板子端）。
     *  连同解析器的缓冲与统计一起归零 —— 报告里"收到多少帧"是会话量而非历史量。 */
    void resetDiag();

    /** 强制重订阅（例如板子重启后） */
    void resubscribe();

private:
    void startRx();
    void stopRx();
    void rxLoop();
    void handleFrame(const Frame& f);
    void noteRx();

    /** 分配下一个请求序号（bit6..0 滚动，请求应答位由 buildFrame 负责） */
    uint8_t nextSeq();

    /**
     * @brief 清空推送缓存（链路断开或接收失败时）
     * @note  必须清 —— 断连后缓存里留着"按下"的旧值，热键判据会**永久停在按下**，
     *        用户表现为"键明明松开了，程序却一直认为按着"。
     */
    void clearPushCache();

    TransportPtr     transport_;
    Parser           parser_;
    /** 保护 parser_：收线程 feed/pop 与 diag()/resetDiag() 是两条线程 */
    mutable std::mutex parserMutex_;
    std::thread      rx_;
    std::atomic<bool> running_{false};
    mutable std::mutex txMutex_;
    std::string      lastError_;

    /* 异步上报缓存 */
    std::atomic<uint8_t> realMask_{0};
    std::atomic<uint8_t> injMask_{0};
    std::atomic<uint64_t> injectionEpoch_{0};
    std::atomic<uint8_t> kbdMod_{0};
    std::array<std::atomic<uint8_t>, 6> kbdKeys_{};
    /** 见 pushValid() 的说明 */
    std::atomic<bool>    pushValid_{false};
    /** 最近一次 ASYNC_EVENT（诊断用） */
    std::atomic<uint8_t> lastEvent_{0};
    std::atomic<uint8_t> lastEventArg_{0};
    std::atomic<uint8_t> boardFault_{0};      /* EVT_FAULT 的最近取值 */
    std::atomic<int> gamepadLayout_{-1};
    std::atomic<uint32_t> gamepadPhysical_{0};
    std::atomic<bool> gamepadPhysicalValid_{false};

    /* 请求应答匹配 */
    mutable std::mutex      reqMutex_;
    std::condition_variable reqCv_;
    /** 应答池条目。★ 带一个"到达时的请求计数"，用于把**陈旧应答**挡在门外：
     *   固件 ACK 的 payload 只有 7 位序号（128 次就绕回），光比序号在绕回后
     *   是无解的；但"应答必须发生在我发出请求**之后**"这条永远成立，
     *   所以给每个到达的应答记下当时的请求计数，只有 >= 本次请求计数的才算数。 */
    struct PendingReply
    {
        Frame    f;
        uint64_t arrivedAfterReq;   /* 入池时的 reqIssued_ 值 */
    };
    std::vector<PendingReply> replies_;
    std::atomic<uint64_t>  reqIssued_{0};   /* 已发出的请求计数（单调递增，不绕回） */

    /* 诊断 */
    std::atomic<uint64_t> txFrames_{0};
    std::atomic<uint64_t> nakBusy_{0};
    std::atomic<uint64_t> asyncButtonCnt_{0};
    std::atomic<uint64_t> asyncEventCnt_{0};
    std::atomic<uint64_t> lastRxTickMs_{0};
    std::atomic<bool>     everLinked_{false};

    std::atomic<uint8_t>  txSeq_{0};
    std::atomic<uint8_t>  reqSeq_{0};
    std::atomic<uint8_t>  reqCmd_{0};

    std::atomic<bool>     subAsync_{false};
};

} // namespace janus
