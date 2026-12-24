/**
 * @file    janus_connection.cpp
 * @brief   Janus 连接层实现
 *
 * 线程模型（刻意简单，避免锁竞争影响瞄准路径）：
 *
 *   收线程（1 个）  recv → 解析 → 分发
 *                     ├─ ASYNC_BUTTON/KEY → 写原子缓存（主线程无锁只读）
 *                     └─ RESP_*           → 入 replies_ 并唤醒等待者
 *
 *   调用线程（Apotheosis 的瞄准线程）
 *                     └─ sendFrame：只加一把 tx 锁，写完即返回，**不等任何应答**
 *
 * txMutex_ 只串行化发送；串口通过独立的 overlapped 操作并行收发。
 * 不等待协议 ACK，也不把注入命令放进后台软件发送队列。
 */

#include "janus_connection.h"

#include <chrono>

namespace janus
{

namespace
{
    using Clock = std::chrono::steady_clock;

    uint64_t nowMs()
    {
        return static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                Clock::now().time_since_epoch()).count());
    }
}

/* ============================ 构造 / 析构 ============================ */

JanusConnection::JanusConnection(TransportPtr transport)
    : transport_(std::move(transport))
{
    if (transport_ && transport_->ok())
    {
        /* 收线程用 1ms 超时做节流：既不空转烧 CPU，也不会让推送滞留太久。
         * 按键推送的时效性直接决定热键手感，所以这里不放大到 10ms。 */
        transport_->setRecvTimeout(1);
        startRx();
    }
    else
    {
        lastError_ = transport_ ? transport_->lastError() : "传输为空";
    }
}

JanusConnection::~JanusConnection()
{
    stopRx();
}

std::unique_ptr<JanusConnection> JanusConnection::openUdp(const std::string& ip,
                                                          uint16_t port,
                                                          std::string& err)
{
    auto t = makeUdpTransport(ip, port, 0 /* 系统分配源端口 */, err);
    if (!t) { return nullptr; }
    return std::make_unique<JanusConnection>(std::move(t));
}

std::unique_ptr<JanusConnection> JanusConnection::openSerial(const std::string& portName,
                                                             unsigned baud,
                                                             std::string& err)
{
    auto t = makeSerialTransport(portName, baud, err);
    if (!t) { return nullptr; }
    return std::make_unique<JanusConnection>(std::move(t));
}

SerialBaudChange JanusConnection::changeSerialBaud(unsigned baud, std::string& error)
{
    stopRx();
    const auto result = transport_->changeSerialBaud(baud, error);
    if (result == SerialBaudChange::Changed) {
        parser_.reset();
        replies_.clear();
        clearPushCache();
    }
    startRx();
    return result;
}

/* ============================ 收线程 ============================ */

void JanusConnection::startRx()
{
    running_.store(true, std::memory_order_release);
    rx_ = std::thread([this] { rxLoop(); });
}

void JanusConnection::stopRx()
{
    if (!running_.exchange(false, std::memory_order_acq_rel))
    {
        return;
    }
    /* 唤醒可能正在等待的 request() */
    reqCv_.notify_all();
    if (rx_.joinable())
    {
        rx_.join();
    }
}

void JanusConnection::rxLoop()
{
    uint8_t buf[512];

    while (running_.load(std::memory_order_acquire))
    {
        const int n = transport_->recv(buf, sizeof(buf));
        if (n < 0)
        {
            /* 链路出错：交给传输层记录，这里不结束线程 ——
             * 上层通过 diag().idleMs 判断"多久没数据"，自行决定是否重连。
             *
             * ★ 同时把推送缓存标成"不可信"：链路有错之后缓存里的值已经无从保证，
             *   继续拿它当"物理按键状态"会得出错误判据。 */
            clearPushCache();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }

        /* ★ n == 0（超时）时**也必须**走下面的取帧循环。
         *   帧是从 parser_ 的缓冲里 pop 的，一次 recv 可能已经喂进多帧；
         *   原来 n == 0 直接 continue，会把上一轮没来得及 pop 的余帧一直压着，
         *   直到下一次真的收到字节才处理 —— 突发 >16 帧时表现为"按键状态延迟"。 */
        std::vector<Frame> got;
        {
            /* parser_ 与 diag()/resetDiag() 共享，必须互斥。
             * 只在解析段持锁，handleFrame 放在锁外（它自己要拿 reqMutex_）。 */
            std::lock_guard<std::mutex> lk(parserMutex_);
            if (n > 0)
            {
                noteRx();
                parser_.feed(buf, static_cast<size_t>(n));
            }

            Frame f;
            while (parser_.pop(f))
            {
                got.push_back(std::move(f));
            }
        }

        for (const auto& f : got)
        {
            handleFrame(f);
        }
    }
}

void JanusConnection::noteRx()
{
    lastRxTickMs_.store(nowMs(), std::memory_order_relaxed);
    /* 帧计数由 parser_ 统计（diag().rxFrames = parser_.okFrames()），
     * 这里不再做无意义的计数操作。 */
    everLinked_.store(true, std::memory_order_relaxed);
}

void JanusConnection::clearPushCache()
{
    realMask_.store(0, std::memory_order_relaxed);
    injMask_.store(0, std::memory_order_relaxed);
    kbdMod_.store(0, std::memory_order_relaxed);
    for (size_t i = 0; i < kbdKeys_.size(); ++i)
    {
        kbdKeys_[i].store(0, std::memory_order_relaxed);
    }
    pushValid_.store(false, std::memory_order_relaxed);

    /* ★★ 故障码也要作废：链路断过之后我们**无法知道**板子是否已经复位、
     *   故障是否已经清除。留着旧值会让界面一直显示一个早已不存在的故障
     *   （例如板子重启前的那条）。重连后板子在订阅时会主动推当前故障态
     *   （见固件 cmd_sub_async），所以清成 0 是安全的。 */
    boardFault_.store(0, std::memory_order_relaxed);
    gamepadLayout_.store(-1,std::memory_order_release);
    gamepadPhysicalValid_.store(false,std::memory_order_release);
    gamepadPhysical_.store(0,std::memory_order_relaxed);
    injectionEpoch_.fetch_add(1, std::memory_order_release);
}

/* ============================ 帧分发 ============================ */

void JanusConnection::handleFrame(const Frame& f)
{
    switch (f.cmd)
    {
    case kAsyncButton:
    {
        uint8_t realMask = 0, injMask = 0;
        if (parseAsyncButton(f, realMask, injMask))
        {
            /* ★ 写原子缓存。主线程读这些值，零 I/O —— 
             *   这是 Apotheosis "1ms 轮询读本地内存" 得以成立的关键。 */
            realMask_.store(realMask, std::memory_order_relaxed);
            injMask_.store(injMask, std::memory_order_relaxed);
            /* 收到过有效推送 → 缓存从此"可信"（驱动层据此决定返回 0/1 还是 -1） */
            pushValid_.store(true, std::memory_order_relaxed);
            asyncButtonCnt_.fetch_add(1, std::memory_order_relaxed);
        }
        return;
    }

    case kAsyncGamepad:
        if(f.payload.size()==4){
            const uint32_t buttons=f.payload[0]|(uint32_t(f.payload[1])<<8)|
                (uint32_t(f.payload[2]>30)<<16)|(uint32_t(f.payload[3]>30)<<17);
            gamepadPhysical_.store(buttons,std::memory_order_relaxed);gamepadPhysicalValid_.store(true,std::memory_order_release);
        }return;
    case kAsyncKey:
    {
        if (f.payload.size() >= 7u)
        {
            kbdMod_.store(f.payload[0], std::memory_order_relaxed);
            for (size_t i = 0; i < 6u; ++i)
            {
                kbdKeys_[i].store(f.payload[1u + i], std::memory_order_relaxed);
            }
            pushValid_.store(true, std::memory_order_relaxed);
        }
        return;
    }

    case kAsyncEvent:
    {
        asyncEventCnt_.fetch_add(1, std::memory_order_relaxed);

        /* A lost link invalidates physical snapshots. EVT_WATCHDOG instead
         * reports the firmware's command-idle injection panic: USB physical
         * input stays live and its held keys remain valid. Erasing them here
         * would disable a held hotkey until its next physical transition. */
        uint8_t evt = 0, arg = 0;
        if (parseAsyncEvent(f, evt, arg))
        {
            lastEvent_.store(evt, std::memory_order_relaxed);
            lastEventArg_.store(arg, std::memory_order_relaxed);
            if(evt==kEvtGamepadLayout && (arg==0 || arg==1 || arg==3))gamepadLayout_.store(arg,std::memory_order_release);
            if (evt == kEvtLinkDown)
            {
                clearPushCache();
            }
            if (evt == kEvtWatchdog)
            {
                injMask_.store(0, std::memory_order_relaxed);
                injectionEpoch_.fetch_add(1, std::memory_order_release);
            }
            if(evt==kEvtInjGuard){
                // Firmware pushes changed button state before this event.
                // A keyboard-only guard must not clear a still-held mouse.
                injectionEpoch_.fetch_add(1,std::memory_order_release);
            }
            if (evt == kEvtFault)
            {
                /* ★ 故障码单独留一份（不能只看"最后一个事件"——
                 *   后面随便来一条 EVT_HOST_DEV 就把它盖掉了）。
                 *   界面据此显示"板子故障码 0xE4"，这是上板子排查时
                 *   最想知道的一件事：板子到底为什么不动。 */
                boardFault_.store(arg, std::memory_order_relaxed);
            }
        }
        return;
    }

    case kRespNak:
    {
        if (f.payload.size() >= 2u && f.payload[1] == kNakBusy)
        {
            nakBusy_.fetch_add(1, std::memory_order_relaxed);
        }
        /* NAK 也要唤醒等待者（让 request 立刻失败而不是等满超时） */
        break;
    }

    default:
        break;
    }

    /* 应答帧：按 (命令码, 序号) 匹配，唤醒 request() */
    {
        std::lock_guard<std::mutex> lk(reqMutex_);
        replies_.push_back(PendingReply{ f, reqIssued_.load(std::memory_order_relaxed) });
        if (replies_.size() > 16u)
        {
            replies_.erase(replies_.begin());       /* 防止无限堆积 */
        }
    }
    reqCv_.notify_all();
}

/* ============================ 发送 ============================ */

bool JanusConnection::sendFrame(const std::vector<uint8_t>& frame)
{
    return sendFrame(std::span<const uint8_t>(frame));
}

bool JanusConnection::sendCommand(uint8_t cmd, std::span<const uint8_t> payload)
{
    std::array<uint8_t, kMaxFrame> frame;
    const size_t length = buildFrameTo(frame, cmd, 0, false, payload);
    return length && sendFrame(std::span<const uint8_t>(frame.data(), length));
}

bool JanusConnection::sendFrame(std::span<const uint8_t> frame)
{
    if (!transport_ || !transport_->ok() || frame.empty())
    {
        return false;
    }

    std::lock_guard<std::mutex> lk(txMutex_);
    const int n = transport_->send(frame.data(), frame.size());
    if (n == static_cast<int>(frame.size()))
    {
        txFrames_.fetch_add(1, std::memory_order_relaxed);
        return true;
    }
    return false;
}

uint8_t JanusConnection::nextSeq()
{
    return static_cast<uint8_t>(reqSeq_.fetch_add(1, std::memory_order_relaxed) & kSeqMask);
}

bool JanusConnection::request(uint8_t cmd, bool ackReq, const std::vector<uint8_t>& payload,
                              uint8_t expectCmd, Frame& reply, int timeoutMs)
{
    /* ★ 序号在这里统一分配，发送与等待用的是**同一个** seq ——
     *   调用方无从写错（以前是调用方自己组帧、自己传期望命令码，
     *   序号对不上也没人发现，表现就是"陈旧 ACK 让新请求假成功"）。 */
    const uint8_t seq = nextSeq();
    /* ★ 先记账再发送：之后到达的应答一定"发生在我这条请求之后"。
     *   迟到的旧应答（哪怕序号绕回后撞上）的 arrivedAfterReq 会小于本值 → 被排除。 */
    const uint64_t myReq = reqIssued_.fetch_add(1, std::memory_order_relaxed) + 1u;
    if (!sendFrame(buildFrame(cmd, seq, ackReq, payload)))
    {
        return false;
    }

    const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    std::unique_lock<std::mutex> lk(reqMutex_);

    /* 匹配规则（对应固件 dispatch.c 的应答格式）：
     *   · RESP_ACK = u8 seq       → 必须 payload[0] == 本次 SEQ
     *   · RESP_NAK = u8 seq,reason→ 必须 payload[0] == 本次 SEQ
     *   · RESP_VERSION / RESP_STATS 的负载里**没有序号字段**，只能按命令码匹配
     * 不匹配的回复留在池里（由 16 条上限兜底），**绝不**拿来当本次的应答。 */
    /* ★ 查询类响应：判断"这一份负载里有没有序号回显"。
     *   新固件在负载末尾追加 1 字节 = 请求 SEQ；老固件没有。
     *   判据按各响应的**固定字段长度**给出（拒因记录是变长，单独算）。
     *   ★ 只给 version/stats 做严格匹配是不够的 —— 新的诊断响应
     *     （三态 / 单键 / API 版本 / 拒因）同样存在"迟到的同类响应"问题，
     *     它们也都带回了序号，那就应当一并用它来判。 */
    const auto echoIndex = [&](const Frame& f) -> long
    {
        const size_t n = f.payload.size();
        if (expectCmd == kRespVersion    && n == kRespVersionLen + kSeqEchoLen) { return (long)kRespVersionLen; }
        if (expectCmd == kRespStats      && n == kStatsLen       + kSeqEchoLen) { return (long)kStatsLen; }
        if (expectCmd == kRespApiVersion && n == kApiVersionLen  + kSeqEchoLen) { return (long)kApiVersionLen; }
        if (expectCmd == kRespButtonSrc  && n == kButtonSrcLen   + kSeqEchoLen) { return (long)kButtonSrcLen; }
        if (expectCmd == kRespKeyState   && n == kKeyStateLen    + kSeqEchoLen) { return (long)kKeyStateLen; }
        if (expectCmd == kRespPerf && n == 53u) { return 52; }
        if (expectCmd == kRespGamepad && (n == GP_BASE_BYTES+1u || n == GP_WIRE_BYTES+1u)) { return (long)n-1; }
        if (expectCmd == kRespGamepadControls && n == GP_CONTROLS_BYTES+1u) { return GP_CONTROLS_BYTES; }
        if (expectCmd == kRespGamepadDelays && n == GP_SWAP_DELAY_BYTES+1u) { return GP_SWAP_DELAY_BYTES; }
        if (expectCmd == kRespGamepadDelay && n == 3u) { return 2u; }
        if (expectCmd == kRespGamepadInputs && n == GP_INPUT_EXTENSION_BYTES+1u) { return GP_INPUT_EXTENSION_BYTES; }
        if (expectCmd == kRespGamepadResponse && n == GP_RESPONSE_BYTES+1u) { return GP_RESPONSE_BYTES; }
        if (expectCmd == kRespNetwork && n == 17u) { return 16; }
        if (expectCmd == kRespHidDiag && n >= 13u && n <= 64u) { return (long)(n-1u); }
        /* 拒因响应是变长：1(条数) + n*4 + 1(回显) → (n-2) 必须是 4 的倍数 */
        if (expectCmd == kRespRejects && n >= 2u && ((n - 2u) % 4u) == 0u)
        {
            return (long)(n - 1u);
        }
        return -1;      /* 没有回显（老固件，或长度不对）→ 退化成按命令码匹配 */
    };

    const auto matches = [&](const PendingReply& p)
    {
        const Frame& f = p.f;
        if (f.cmd == kRespAck || f.cmd == kRespNak)
        {
            return p.arrivedAfterReq >= myReq &&
                   !f.payload.empty() && f.payload[0] == seq;
        }
        if (f.cmd != expectCmd) { return false; }
        if(expectCmd==kRespPerf && f.payload.size()!=53u)return false;
        if(expectCmd==kRespGamepad && f.payload.size()!=GP_BASE_BYTES+1u && f.payload.size()!=GP_WIRE_BYTES+1u)return false;
        if(expectCmd==kRespGamepadResponse && f.payload.size()!=GP_RESPONSE_BYTES+1u)return false;
        if(expectCmd==kRespNetwork && f.payload.size()!=17u)return false;
        if(expectCmd==kRespHidDiag && (f.payload.size()<13u || f.payload.size()>64u))return false;

        /* 有回显 → 必须与本次请求的序号一致（拒绝"迟到的同类响应"）；
         * 没有回显（老固件）→ 只能按命令码匹配。 */
        {
            const long idx = echoIndex(f);
            if (idx >= 0) { return f.payload[(size_t)idx] == seq; }
        }
        return true;
    };

    for (;;)
    {
        for (auto it = replies_.begin(); it != replies_.end(); )
        {
            /* 早于本次请求到达的应答一律作废并丢弃：
             * 它不可能是给这次的（我们还没发出去），留着还会在序号绕回后
             * 变成"假成功"。见 PendingReply 的说明。 */
            if (it->arrivedAfterReq < myReq)
            {
                it = replies_.erase(it);
                continue;
            }
            if (matches(*it))
            {
                /* NAK 也当"有回复了"返回给调用方 —— 由它自己解析（解析失败即失败），
                 * 但必须等满超时的那条路径不能在这里被绕过。 */
                reply = it->f;
                replies_.erase(it);
                return true;
            }
            ++it;
        }

        if (reqCv_.wait_until(lk, deadline) == std::cv_status::timeout)
        {
            return false;
        }
        if (!running_.load(std::memory_order_acquire))
        {
            return false;
        }
    }
}

/* ============================ 异步上报 ============================ */

void JanusConnection::realKbdKeys(uint8_t* out) const noexcept
{
    if (out == nullptr) { return; }
    for (size_t i = 0; i < 6u; ++i)
    {
        out[i] = kbdKeys_[i].load(std::memory_order_relaxed);
    }
}

bool JanusConnection::setAsyncSubscription(bool on)
{
    /* 订阅成功与否直接决定热键能不能用，所以**要一次应答**确认。
     *
     * ★ 曾经在组帧后用 `frame[3] |= kSeqAckReq` 补 ACK 位 —— 那是个 bug：
     *   改 SEQ 会破坏 CRC，固件按 CRC 错整帧丢弃，表现是"订阅无声失败、
     *   热键完全没反应"。现在由 request() 组帧时就带上 ACK 位，绝不事后改帧，
     *   而且发送/等待共用同一个 SEQ。 */
    Frame reply;
    const bool ok = request(kCmdSubAsync, /* ackReq = */ true,
                            { static_cast<uint8_t>(on ? 1u : 0u) },
                            kRespAck, reply, 300) &&
                    reply.cmd == kRespAck && reply.payload.size() == 1u;
    if (ok)
    {
        subAsync_.store(on, std::memory_order_relaxed);
    }
    return ok;
}

void JanusConnection::resubscribe()
{
    if (subAsync_.load(std::memory_order_relaxed))
    {
        (void)setAsyncSubscription(true);
    }
}

bool JanusConnection::queryVersion(VersionInfo& out, int timeoutMs)
{
    Frame reply;
    if (!request(kCmdGetVersion, /* ackReq = */ true, {}, kRespVersion, reply, timeoutMs))
    {
        return false;
    }
    return parseVersion(reply, out);
}

bool JanusConnection::queryStats(Stats& out, int timeoutMs)
{
    Frame reply;
    if (!request(kCmdGetStats, /* ackReq = */ true, {}, kRespStats, reply, timeoutMs))
    {
        return false;
    }
    /* 注意：NAK 也会走到这里（request 认为"有回复了"），但 parseStats 按命令码
     * 复核，NAK 会被拒 → 返回 false。这个"解析即复核"的链路刻意保留。 */
    return parseStats(reply, out);
}

/* ============================ 状态 / 诊断 ============================ */

bool JanusConnection::isOpen() const
{
    return transport_ && transport_->ok();
}

JanusConnection::Diag JanusConnection::diag() const
{
    Diag d;
    d.txFrames    = txFrames_.load(std::memory_order_relaxed);
    {
        /* parser_ 的统计量由收线程在写（feed/pop），这里必须同锁读 ——
         * 否则 diag() 与收线程并发时读到的是撕裂的计数（旧代码就是这样）。 */
        std::lock_guard<std::mutex> lk(parserMutex_);
        d.rxFrames = parser_.okFrames();
        d.crcErrors = parser_.crcErrors();
        d.dropped = parser_.droppedBytes();
    }
    d.nakBusy     = nakBusy_.load(std::memory_order_relaxed);
    d.asyncButton = asyncButtonCnt_.load(std::memory_order_relaxed);
    d.asyncEvent  = asyncEventCnt_.load(std::memory_order_relaxed);
    d.linkUp      = everLinked_.load(std::memory_order_relaxed);

    const uint64_t last = lastRxTickMs_.load(std::memory_order_relaxed);
    if (last == 0u)
    {
        d.idleMs = 0xFFFFFFFFu;         /* 从未收到过任何字节 */
    }
    else
    {
        const uint64_t n = nowMs();
        d.idleMs = static_cast<uint32_t>(n - last);
    }
    return d;
}

void JanusConnection::resetDiag()
{
    txFrames_.store(0, std::memory_order_relaxed);
    nakBusy_.store(0, std::memory_order_relaxed);
    asyncButtonCnt_.store(0, std::memory_order_relaxed);
    asyncEventCnt_.store(0, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(parserMutex_);
        parser_.reset();                /* 只清缓冲与 ready 队列，统计另见下句 */
        /* Parser::reset() 刻意不清统计（它们是会话累计值，见 janus_proto.cpp），
         * 所以这里显式重建解析器来把 okFrames/crcErrors/droppedBytes 归零。 */
        parser_ = Parser{};
    }
}

} // namespace janus
