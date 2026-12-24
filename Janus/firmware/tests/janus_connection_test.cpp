/**
 * @file    janus_connection_test.cpp
 * @brief   Janus 连接层单元测试（假传输，不需要板子/网络）
 *
 * 为什么值得测这一层：
 *   `physicalButtonPressed()` 的正确性完全取决于"推送是否进了本地缓存"。
 *   这条链一旦断了，症状是**热键完全没反应** —— 而那种问题在实机上极难定位
 *   （你会怀疑硬件、怀疑固件、怀疑协议，其实是缓存没填）。
 *
 *   用假传输可以把这条链拆开逐段验证，而且跑得飞快。
 *
 * 编译：见 tests/verify_janus_proto.sh 末尾 / 或直接
 *   c++ -std=c++20 -I<janus> tests/janus_connection_test.cpp janus_connection.cpp janus_proto.cpp
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#include "janus_connection.h"
#include "janus_proto.h"

/* ---- 驱动层用例（t13）需要 JanusDriver：它才是 IDriver 的实现方 ---- */
#include "mouse/janus_driver.h"
#include "mouse/am_trigger.h"

/* ---- 固件侧（C）：t7 要用**固件真实的解析器**读我们发出去的字节 ---- */
extern "C" {
#include "proto.h"
}

/* ---- 平台工厂的桩：本测试不碰真实 I/O ----
 * janus_connection.cpp 里的 openUdp/openSerial 引用这两个符号，
 * 链接时需要它们存在。测试永远不调用。 */
namespace janus
{
TransportPtr makeUdpTransport(const std::string&, uint16_t, uint16_t, std::string& err)
{
    err = "stub";
    return nullptr;
}
TransportPtr makeSerialTransport(const std::string&, unsigned, std::string& err)
{
    err = "stub";
    return nullptr;
}
} // namespace janus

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

/* ============================ 假传输 ============================ */

/**
 * 一个可控的双向管道：
 *   pushFromBoard()  —— 模拟"板子发来字节"
 *   sentFrames()     —— 取回"上位机发出去的字节"
 *
 * recv 用条件变量阻塞，所以数据一推进来收线程立刻醒，
 * 测试不需要 sleep 等待 —— 既快又不会 flaky。
 */
class FakeTransport final : public janus::ITransport
{
public:
    int send(const uint8_t* data, size_t len) override
    {
        std::lock_guard<std::mutex> lk(m_);
        sent_.emplace_back(data, data + len);
        return static_cast<int>(len);
    }

    int recv(uint8_t* buf, size_t cap) override
    {
        std::unique_lock<std::mutex> lk(m_);
        cv_.wait_for(lk, std::chrono::milliseconds(timeoutMs_),
                     [this] { return !inbox_.empty() || failNext_; });
        if (failNext_)
        {
            failNext_ = false;
            return -1;
        }
        if (inbox_.empty())
        {
            return 0;
        }
        const size_t n = std::min(cap, inbox_.size());
        std::memcpy(buf, inbox_.data(), n);
        inbox_.erase(inbox_.begin(), inbox_.begin() + static_cast<long>(n));
        return static_cast<int>(n);
    }

    bool ok() const override { return ok_; }
    const char* name() const override { return "fake"; }
    const std::string& lastError() const override { return err_; }
    void setRecvTimeout(int ms) override { timeoutMs_ = ms > 0 ? ms : 1; }

    /* --- 测试接口 --- */

    void push(const std::vector<uint8_t>& v)
    {
        {
            std::lock_guard<std::mutex> lk(m_);
            inbox_.insert(inbox_.end(), v.begin(), v.end());
        }
        cv_.notify_all();
    }
    void push(const uint8_t* d, size_t n) { push(std::vector<uint8_t>(d, d + n)); }
    void pushText(const char* s)
    {
        push(reinterpret_cast<const uint8_t*>(s), std::strlen(s));
    }
    void failOnce()
    {
        {
            std::lock_guard<std::mutex> lk(m_);
            failNext_ = true;
        }
        cv_.notify_all();
    }
    void setOk(bool v) { ok_ = v; }

    size_t sentCount() const
    {
        std::lock_guard<std::mutex> lk(m_);
        return sent_.size();
    }
    std::vector<uint8_t> sentAt(size_t i) const
    {
        std::lock_guard<std::mutex> lk(m_);
        return (i < sent_.size()) ? sent_[i] : std::vector<uint8_t>{};
    }
    void clearSent()
    {
        std::lock_guard<std::mutex> lk(m_);
        sent_.clear();
    }

private:
    mutable std::mutex      m_;
    std::condition_variable cv_;
    std::vector<uint8_t>    inbox_;
    std::vector<std::vector<uint8_t>> sent_;
    bool ok_        = true;
    bool failNext_  = false;
    int  timeoutMs_ = 1;
    std::string err_;
};

/* ============================ 辅助 ============================ */

/** 等一小会儿，让收线程处理完推送。
 *  因为 recv 是被 cv 唤醒的，这里给一帧的处理留 20ms 足够有余。 */
static void settle(int ms = 20)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

/**
 * 假传输的"外壳"：连接层是 unique_ptr<ITransport>，会把传输删掉；
 * 但驱动层用例需要在连接析构**之后**还能读到"析构期间发出去的帧"
 * （析构里解除屏蔽 + 停火的那几帧）。所以这里套一层转发，
 * 让连接层删掉的是壳、真对象仍由测试自己持有。
 */
class ForwardTransport final : public janus::ITransport
{
public:
    explicit ForwardTransport(FakeTransport* inner) : inner_(inner) {}
    int send(const uint8_t* d, size_t n) override { return inner_->send(d, n); }
    int recv(uint8_t* b, size_t cap) override { return inner_->recv(b, cap); }
    bool ok() const override { return inner_->ok(); }
    const char* name() const override { return inner_->name(); }
    const std::string& lastError() const override { return inner_->lastError(); }
    void setRecvTimeout(int ms) override { inner_->setRecvTimeout(ms); }

private:
    FakeTransport* inner_;
};

/** 已发出的一帧（拆包后的形状，便于断言） */
struct SentFrame
{
    uint8_t cmd = 0;
    std::vector<uint8_t> payload;
};

/** 把假传输里记着的所有已发帧拆开 */
static std::vector<SentFrame> sentFrames(FakeTransport* fake)
{
    std::vector<SentFrame> out;
    const size_t n = fake->sentCount();
    for (size_t i = 0; i < n; ++i)
    {
        const auto raw = fake->sentAt(i);
        janus::Parser p;
        janus::Frame f;
        p.feed(raw.data(), raw.size());
        if (p.pop(f))
        {
            SentFrame s;
            s.cmd = f.cmd;
            s.payload = f.payload;
            out.push_back(std::move(s));
        }
    }
    return out;
}

/** 有没有发出过这样一帧（命令码 + payload 前两字节） */
static bool sentContains(const std::vector<SentFrame>& all, uint8_t cmd,
                         int p0, int p1)
{
    for (const auto& s : all)
    {
        if (s.cmd != cmd) { continue; }
        const int a = s.payload.size() > 0u ? s.payload[0] : -1;
        const int b = s.payload.size() > 1u ? s.payload[1] : -1;
        if (a == p0 && b == p1) { return true; }
    }
    return false;
}

/**
 * 后台"板子"：对任何置了 ACK 请求位的帧回一个**序号匹配**的 ACK。
 * 驱动层用例需要它 —— JanusDriver 构造时就会做一次 CMD_SUB_ASYNC 握手。
 */
class AutoBoard
{
public:
    explicit AutoBoard(FakeTransport* fake)
        : fake_(fake), th_([this] { run(); }) {}

    ~AutoBoard()
    {
        stop_.store(true);
        if (th_.joinable()) { th_.join(); }
    }

private:
    void run()
    {
        size_t seen = 0;
        while (!stop_.load())
        {
            const size_t n = fake_->sentCount();
            for (; seen < n; ++seen)
            {
                const auto raw = fake_->sentAt(seen);
                janus::Parser p;
                janus::Frame f;
                p.feed(raw.data(), raw.size());
                if (p.pop(f) && f.ackRequested())
                {
                    fake_->push(janus::buildFrame(janus::kRespAck, f.seq, false,
                                  { static_cast<uint8_t>(f.seq & janus::kSeqMask) }));
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    FakeTransport*    fake_;
    std::atomic<bool> stop_{false};
    std::thread       th_;
};

/* ============================ 用例 ============================ */

static void t1_asyncButtonCache()
{
    std::printf("  [1] ★ 按键推送进本地缓存（physicalButtonPressed 的前提）\n");

    auto t = std::make_unique<FakeTransport>();
    FakeTransport* fake = t.get();
    janus::JanusConnection conn(std::move(t));

    CHECK(conn.isOpen());
    CHECK_EQ(conn.realButtonMask(), 0);
    CHECK_EQ(conn.injButtonMask(), 0);

    /* 板子推：real = 右键，inj = 左键 */
    fake->push(janus::buildFrame(janus::kAsyncButton, 0, false,
                                 { janus::kBtnRight, janus::kBtnLeft }));
    settle();

    /* ★ 两路必须分开 —— 这是架构契约 R3 在上位机侧的落点 */
    CHECK_EQ(conn.realButtonMask(), janus::kBtnRight);
    CHECK_EQ(conn.injButtonMask(), janus::kBtnLeft);

    /* 再推一次：人手松开，注入还在 */
    fake->push(janus::buildFrame(janus::kAsyncButton, 0, false, { 0, janus::kBtnLeft }));
    settle();
    CHECK_EQ(conn.realButtonMask(), 0);
    CHECK_EQ(conn.injButtonMask(), janus::kBtnLeft);

    CHECK_EQ(conn.diag().asyncButton, 2u);
}

static void t2_asyncKeyCache()
{
    std::printf("  [2] 键盘推送进缓存\n");

    auto t = std::make_unique<FakeTransport>();
    FakeTransport* fake = t.get();
    janus::JanusConnection conn(std::move(t));

    fake->push(janus::buildFrame(janus::kAsyncKey, 0, false,
                                 { 0x02 /* Shift */, 0x1A /* W */, 0, 0, 0, 0, 0 }));
    settle();

    CHECK_EQ(conn.realKbdMod(), 0x02);
    uint8_t keys[6] = { 0 };
    conn.realKbdKeys(keys);
    CHECK_EQ(keys[0], 0x1A);
    CHECK_EQ(keys[1], 0);

    /* 全松 */
    fake->push(janus::buildFrame(janus::kAsyncKey, 0, false, { 0, 0, 0, 0, 0, 0, 0 }));
    settle();
    conn.realKbdKeys(keys);
    CHECK_EQ(conn.realKbdMod(), 0);
    CHECK_EQ(keys[0], 0);
}

static void t3_noiseAndSplit()
{
    std::printf("  [3] 噪声 / 分片 / CRC 错都不污染缓存\n");

    auto t = std::make_unique<FakeTransport>();
    FakeTransport* fake = t.get();
    janus::JanusConnection conn(std::move(t));

    /* 先来一串固件日志文本 */
    fake->pushText("#link up 6000000bps\r\n#usb enum 1\r\n");
    settle(10);
    CHECK_EQ(conn.realButtonMask(), 0);

    /* 再来一帧好的：必须正常解析 */
    fake->push(janus::buildFrame(janus::kAsyncButton, 0, false, { janus::kBtnLeft, 0 }));
    settle();
    CHECK_EQ(conn.realButtonMask(), janus::kBtnLeft);

    /* 逐字节分片喂一帧：real 置 0、inj 置侧键1 */
    auto frame = janus::buildFrame(janus::kAsyncButton, 0, false, { 0, janus::kBtnSide1 });
    for (uint8_t b : frame)
    {
        fake->push(&b, 1);
    }
    settle();
    CHECK_EQ(conn.injButtonMask(), janus::kBtnSide1);
    CHECK_EQ(conn.realButtonMask(), 0);

    /* 再推一帧把 real 设成中键，作为"被污染检测"的基线 */
    fake->push(janus::buildFrame(janus::kAsyncButton, 0, false, { janus::kBtnMiddle, 0 }));
    settle();
    CHECK_EQ(conn.realButtonMask(), janus::kBtnMiddle);

    /* CRC 错帧：必须被拒，且**不覆盖**基线 */
    auto bad = janus::buildFrame(janus::kAsyncButton, 0, false, { janus::kBtnRight, 0 });
    bad.back() ^= 0xFF;
    fake->push(bad);
    settle();
    CHECK_EQ(conn.realButtonMask(), janus::kBtnMiddle);  /* ★ 没被污染 */
    CHECK(conn.diag().crcErrors >= 1u);

    /* 传输层报错一次：线程不能死，之后的帧仍要能收 */
    fake->failOnce();
    settle(10);
    fake->push(janus::buildFrame(janus::kAsyncButton, 0, false, { janus::kBtnMiddle, 0 }));
    settle();
    CHECK_EQ(conn.realButtonMask(), janus::kBtnMiddle);
}

static void t4_requestReply()
{
    std::printf("  [4] 请求应答匹配（只用于查询类，不在瞄准路径）\n");

    auto t = std::make_unique<FakeTransport>();
    FakeTransport* fake = t.get();
    janus::JanusConnection conn(std::move(t));
    fake->clearSent();

    /* 在另一个线程里扮演板子：见到 GET_VERSION 就回一帧 RESP_VERSION */
    std::thread board([fake]
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < deadline)
        {
            if (fake->sentCount() > 0u)
            {
                auto sent = fake->sentAt(0);
                janus::Parser p;
                janus::Frame f;
                p.feed(sent.data(), sent.size());
                if (p.pop(f) && f.cmd == janus::kCmdGetVersion)
                {
                    std::vector<uint8_t> pl;
                    janus::putU16(pl, 0x0100);
                    janus::putU16(pl, 0x046D);
                    janus::putU16(pl, 0xC0C5);
                    janus::putU32(pl, 0x1FF);
                    pl.push_back(janus::kPassBoth);
                    fake->push(janus::buildFrame(janus::kRespVersion, f.seq, false, pl));
                    return;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    janus::VersionInfo vi;
    CHECK(conn.queryVersion(vi, 1000));
    board.join();

    CHECK_EQ(vi.fwVer, 0x0100);
    CHECK_EQ(vi.vid, 0x046D);
    CHECK_EQ(vi.pid, 0xC0C5);
    CHECK_EQ(vi.caps, 0x1FFu);
    CHECK_EQ(vi.passMode, janus::kPassBoth);
}

static void t5_requestTimeout()
{
    std::printf("  [5] 没人应答时按超时返回 false（不能挂死）\n");

    auto t = std::make_unique<FakeTransport>();
    FakeTransport* fake = t.get();
    janus::JanusConnection conn(std::move(t));

    const auto t0 = std::chrono::steady_clock::now();
    janus::Stats st;
    CHECK(!conn.queryStats(st, 60));                    /* 板子不回 */
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0).count();
    CHECK(ms >= 50);                                    /* 确实等了 */
    CHECK(ms < 400);                                    /* 但没有多等 */
}

static void t6_nakWakes()
{
    std::printf("  [6] NAK 立刻唤醒等待者（不必等满超时）\n");

    auto t = std::make_unique<FakeTransport>();
    FakeTransport* fake = t.get();
    janus::JanusConnection conn(std::move(t));
    fake->clearSent();

    std::thread board([fake]
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < deadline)
        {
            if (fake->sentCount() > 0u)
            {
                auto sent = fake->sentAt(0);
                janus::Parser p;
                janus::Frame f;
                p.feed(sent.data(), sent.size());
                if (p.pop(f) && f.cmd == janus::kCmdGetStats)
                {
                    /* 回一个 NAK(BUSY) */
                    fake->push(janus::buildFrame(janus::kRespNak, f.seq, false,
                                                 { static_cast<uint8_t>(f.seq & janus::kSeqMask),
                                                   janus::kNakBusy }));
                    return;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    const auto t0 = std::chrono::steady_clock::now();
    janus::Stats st;
    const bool ok = conn.queryStats(st, 2000);          /* 给足超时 */
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0).count();
    board.join();

    CHECK(!ok);                                          /* NAK → 失败 */
    CHECK(ms < 300);                                     /* ★ 被立刻唤醒，没等满 2 秒 */
    CHECK_EQ(conn.diag().nakBusy, 1u);
}

static void t7_sendAndVerifyByParser()
{
    std::printf("  [7] ★ 发出去的字节能被固件解析器读懂（端到端）\n");

    auto t = std::make_unique<FakeTransport>();
    FakeTransport* fake = t.get();
    janus::JanusConnection conn(std::move(t));
    fake->clearSent();

    CHECK(conn.sendFrame(janus::cmd::move(12, -8)));
    CHECK(conn.sendFrame(janus::cmd::maskAxis(0, true)));
    CHECK(conn.sendFrame(janus::cmd::panic()));
    settle(5);

    CHECK_EQ(fake->sentCount(), 3u);

    /* 用**固件侧的解析器**解这三帧 —— 这是本测试最有价值的一句 */
    {
        auto b0 = fake->sentAt(0);
        proto_rx_t rx; proto_frame_t f;
        std::memset(&rx, 0, sizeof(rx));
        CHECK_EQ(proto_rx_feed(&rx, b0.data(), static_cast<uint16_t>(b0.size()), &f), 1u);
        CHECK_EQ(f.cmd, CMD_MOVE);
        CHECK_EQ(proto_get_i16(&f.payload[0]), 12);
        CHECK_EQ(proto_get_i16(&f.payload[2]), -8);
    }
    {
        auto b1 = fake->sentAt(1);
        proto_rx_t rx; proto_frame_t f;
        std::memset(&rx, 0, sizeof(rx));
        proto_rx_feed(&rx, b1.data(), static_cast<uint16_t>(b1.size()), &f);
        CHECK_EQ(f.cmd, CMD_MASK_AXIS);
        CHECK_EQ(f.payload[0], 0);
        CHECK_EQ(f.payload[1], 1);
    }
    {
        auto b2 = fake->sentAt(2);
        proto_rx_t rx; proto_frame_t f;
        std::memset(&rx, 0, sizeof(rx));
        proto_rx_feed(&rx, b2.data(), static_cast<uint16_t>(b2.size()), &f);
        CHECK_EQ(f.cmd, CMD_PANIC);
        CHECK(f.seq & PROTO_SEQ_ACK_REQ);                /* PANIC 要求应答 */
    }
}

static void t8_subscription()
{
    std::printf("  [8] 订阅异步上报（热键能用的前提）\n");

    auto t = std::make_unique<FakeTransport>();
    FakeTransport* fake = t.get();
    janus::JanusConnection conn(std::move(t));
    fake->clearSent();

    std::thread board([fake]
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < deadline)
        {
            if (fake->sentCount() > 0u)
            {
                auto sent = fake->sentAt(0);
                janus::Parser p; janus::Frame f;
                p.feed(sent.data(), sent.size());
                if (p.pop(f) && f.cmd == janus::kCmdSubAsync)
                {
                    fake->push(janus::buildFrame(janus::kRespAck, f.seq, false,
                                                 { static_cast<uint8_t>(f.seq & janus::kSeqMask) }));
                    return;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    CHECK(conn.setAsyncSubscription(true));
    board.join();

    /* 发出去的请求必须带 ACK 位（否则永远等不到应答） */
    CHECK_EQ(fake->sentCount(), 1u);
    auto sent = fake->sentAt(0);
    CHECK(!sent.empty());
    if (!sent.empty())
    {
        janus::Parser p; janus::Frame f;
        p.feed(sent.data(), sent.size());
        CHECK(p.pop(f));
        CHECK_EQ(f.cmd, janus::kCmdSubAsync);
        CHECK(f.ackRequested());
        CHECK(!f.payload.empty());
        if (!f.payload.empty())
        {
            CHECK_EQ(f.payload[0], 1);
        }
    }
}

static void t9_diag()
{
    std::printf("  [9] 诊断计数与空闲时间\n");

    auto t = std::make_unique<FakeTransport>();
    FakeTransport* fake = t.get();
    janus::JanusConnection conn(std::move(t));

    CHECK(!conn.diag().linkUp);
    CHECK_EQ(conn.diag().idleMs, 0xFFFFFFFFu);           /* 从未收到过 */

    fake->push(janus::buildFrame(janus::kAsyncButton, 0, false, { 1, 0 }));
    settle();
    CHECK(conn.diag().linkUp);
    CHECK(conn.diag().idleMs < 1000u);

    fake->push(janus::buildFrame(janus::kAsyncEvent, 0, false,
                                 { janus::kEvtWatchdog, 0 }));
    settle();
    CHECK_EQ(conn.diag().asyncEvent, 1u);

    const auto before = conn.diag().txFrames;
    conn.sendFrame(janus::cmd::move(1, 1));
    CHECK_EQ(conn.diag().txFrames, before + 1);

    conn.resetDiag();
    CHECK_EQ(conn.diag().txFrames, 0u);
    CHECK_EQ(conn.diag().asyncButton, 0u);
}

static void t10_lifecycle()
{
    std::printf("  [10] 生命周期：可安全析构 / 传输不可用时不崩\n");

    {
        auto t = std::make_unique<FakeTransport>();
        FakeTransport* fake = t.get();
        auto conn = std::make_unique<janus::JanusConnection>(std::move(t));
        CHECK(conn->isOpen());
        fake->push(janus::buildFrame(janus::kAsyncButton, 0, false, { 1, 0 }));
        settle(5);
        /* 析构时收线程必须能干净退出（不 join 卡死） */
    }
    ++g_pass;
    std::printf("        析构无阻塞 ✓\n");

    {
        FakeTransport* raw = new FakeTransport();
        raw->setOk(false);
        /* 分成两句写，避免 most vexing parse：
         * `JanusConnection c(TransportPtr(raw))` 会被解析成函数声明 */
        janus::TransportPtr tp(raw);
        janus::JanusConnection conn(std::move(tp));
        CHECK(!conn.isOpen());
        CHECK(!conn.sendFrame(janus::cmd::move(1, 1)));   /* 不可用 → 拒绝，不是崩 */
    }
    ++g_pass;
}

static void t11_staleAckRejected()
{
    std::printf("  [11] ★ 陈旧 ACK / NAK 不能满足新请求（必须按 (命令码, 序号) 匹配）\n");

    auto t = std::make_unique<FakeTransport>();
    FakeTransport* fake = t.get();
    janus::JanusConnection conn(std::move(t));
    fake->clearSent();

    /* 池子里先塞两条"上一次请求"的应答：SEQ 都不是即将发出的那次请求的序号。
     * 修复前 request() 只比命令码 → 它会拿这条陈旧 ACK 当本次应答，
     * panicNow() 于是返回**假的 true**（停火命令根本没被确认）。 */
    fake->push(janus::buildFrame(janus::kRespAck, 0, false, { 0x07 }));
    fake->push(janus::buildFrame(janus::kRespNak, 0, false,
                                 { 0x08, static_cast<uint8_t>(janus::kNakBusy) }));
    settle();

    const auto t0 = std::chrono::steady_clock::now();
    janus::Frame reply;
    const bool stale = conn.request(janus::kCmdPanic, true, {},
                                    janus::kRespAck, reply, 120);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0).count();

    CHECK(!stale);                      /* ★ 陈旧 ACK 不能满足新请求 —— 本用例的核心 */
    CHECK(ms >= 100);                   /* 确实等满了超时（而不是被陈旧帧"秒满足"） */
    CHECK(ms < 400);
    CHECK_EQ(fake->sentCount(), 1u);    /* 请求确实发出去了（不是"压根没发"） */

    /* ── 反向对照：真板子按**本次** SEQ 回 ACK 时，请求必须成功 ──
     *   免得上面的断言退化成"永远返回 false"的同义词。 */
    std::thread board([fake]
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < deadline)
        {
            const size_t n = fake->sentCount();
            for (size_t i = 0; i < n; ++i)
            {
                const auto sent = fake->sentAt(i);
                janus::Parser p; janus::Frame f;
                p.feed(sent.data(), sent.size());
                if (p.pop(f) && f.cmd == janus::kCmdSaveConfig)
                {
                    fake->push(janus::buildFrame(janus::kRespAck, f.seq, false,
                                  { static_cast<uint8_t>(f.seq & janus::kSeqMask) }));
                    return;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    janus::Frame reply2;
    CHECK(conn.request(janus::kCmdSaveConfig, true, {}, janus::kRespAck, reply2, 1000));
    CHECK_EQ(reply2.payload.size(), 1u);
    board.join();
}

/**
 * [11b] ★ 陈旧 ACK 与本次请求**序号撞上**时，也不能被当成本次应答。
 *
 * 为什么必须测这个：固件 ACK 的 payload 只有 **7 位序号**（128 次就绕回），
 * 所以"只比序号"在序号重复时天然失效 —— 那时候唯一的判据是
 * "应答必须发生在请求之后"（给每个入池应答记下到达时的请求计数，
 * 只有 >= 本次请求计数的才算数，见 PendingReply 的说明）。
 *
 * 构造（关键是把序号**撞上**，否则光比序号就已经能挡掉了、测不到东西）：
 *   SEQ 从 0 开始，第 k 条请求的序号 = (k-1) mod 128。
 *   池子里先放一条序号 0x07 的陈旧 ACK，然后发 7 条请求（序号 0..6，都不撞），
 *   第 8 条请求（序号正好 0x07）用 PANIC —— 修复前它会被那条陈旧 ACK "秒满足"
 *   并返回**假的 true**（停火命令根本没被确认）。
 *
 * 注意：这条用例**故意不绕回**。绕回本身不增加鉴别力（真正决定成败的是
 * "序号撞上 + 应答早于请求"），而任何一条中间的请求只要序号撞上就会把陈旧项
 * 消费掉 —— 所以最干净的构造就是"第一条撞序号的请求"。
 */
static void t11b_stale_reply_seq_collision()
{
    std::printf("  [11b] ★ 陈旧 ACK 与本次请求序号撞上(after 序号重复)也不能满足新请求\n");

    auto t = std::make_unique<FakeTransport>();
    FakeTransport* fake = t.get();
    janus::JanusConnection conn(std::move(t));
    fake->clearSent();

    /* 一条无人认领的陈旧 ACK：序号 0x07 */
    fake->push(janus::buildFrame(janus::kRespAck, 0, false, { 0x07 }));
    settle();

    /* 7 条请求：序号 0..6，都不与 0x07 相撞，让陈旧项留在池子里 */
    for (int i = 0; i < 7; ++i)
    {
        janus::Frame r;
        (void)conn.request(janus::kCmdGetStats, true, {}, janus::kRespStats, r, 1);
    }

    /* 第 8 条请求：序号 = 7 = 0x07 —— 与陈旧 ACK 撞上 */
    const auto t0 = std::chrono::steady_clock::now();
    janus::Frame reply;
    const bool ok = conn.request(janus::kCmdPanic, true, {}, janus::kRespAck, reply, 120);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0).count();

    CHECK(!ok);                     /* ★ 不能拿"早于本次请求"的应答当真 */
    CHECK(ms >= 100);               /* 确实等满了超时 */

    /* ── 反向对照：真板子按本次 SEQ 回 ACK，必须成功 ──
     *  （免得上面的断言退化成"永远返回 false"的同义词）
     *
     * ★ 这里必须**一直应答到窗口结束**，不能"答一条就 return"：
     *   线程比请求先启动，第一轮扫描看到的还是**上一条**（已经超时的）PANIC 帧，
     *   答完就退出的话，真正的新请求永远等不到应答 —— 这个坑表现为
     *   "这条对照用例偶发失败"，而不是稳定失败（2026-10-15 实测踩到）。 */
    std::atomic<bool> stop{false};
    std::thread board([fake, &stop]
    {
        while (!stop.load())
        {
            const size_t n = fake->sentCount();
            for (size_t i = n; i > 0; --i)
            {
                const auto sent = fake->sentAt(i - 1);
                janus::Parser p; janus::Frame f;
                p.feed(sent.data(), sent.size());
                if (p.pop(f) && f.cmd == janus::kCmdPanic)
                {
                    fake->push(janus::buildFrame(janus::kRespAck, f.seq, false,
                                  { static_cast<uint8_t>(f.seq & janus::kSeqMask) }));
                    break;      /* 只答最新的那条，然后继续轮询 */
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    janus::Frame reply3;
    const bool controlOk = conn.request(janus::kCmdPanic, true, {}, janus::kRespAck, reply3, 1000);
    stop.store(true);
    CHECK(controlOk);
    CHECK_EQ(reply3.payload.size(), 1u);
    board.join();
}

static void t12_pushValidityAndLinkDown()
{
    std::printf("  [12] ★ 推送缓存可信性：断连事件必须作废缓存（否则热键永久停在按下）\n");

    auto t = std::make_unique<FakeTransport>();
    FakeTransport* fake = t.get();
    janus::JanusConnection conn(std::move(t));

    /* 一次推送都没收到 → 缓存不可信 */
    CHECK(!conn.pushValid());

    fake->push(janus::buildFrame(janus::kAsyncButton, 0, false,
                                 { janus::kBtnLeft, 0 }));
    fake->push(janus::buildFrame(janus::kAsyncKey, 0, false,
                                 { 0x02, 0x1A, 0, 0, 0, 0, 0 }));
    settle();
    CHECK(conn.pushValid());
    CHECK_EQ(conn.realButtonMask(), janus::kBtnLeft);
    CHECK_EQ(conn.realKbdMod(), 0x02);

    /* ★ 链路断开事件：真实按键状态已无从保证 → 缓存必须清空并标为不可信 */
    fake->push(janus::buildFrame(janus::kAsyncEvent, 0, false,
                                 { janus::kEvtLinkDown, 0 }));
    settle();
    CHECK(!conn.pushValid());
    CHECK_EQ(conn.realButtonMask(), 0);          /* 不再"永久停在按下" */
    CHECK_EQ(conn.realKbdMod(), 0);
    uint8_t keys[6] = { 1, 1, 1, 1, 1, 1 };
    conn.realKbdKeys(keys);
    CHECK_EQ(keys[0], 0);
    CHECK_EQ(conn.lastEvent(), janus::kEvtLinkDown);

    /* 链路恢复 + 重新推送 → 又可信用 */
    fake->push(janus::buildFrame(janus::kAsyncButton, 0, false,
                                 { janus::kBtnRight, 0 }));
    settle();
    CHECK(conn.pushValid());
    CHECK_EQ(conn.realButtonMask(), janus::kBtnRight);

    /* 注入空闲保护保留真实按键；用户仍可一直按住热键。 */
    fake->push(janus::buildFrame(janus::kAsyncEvent, 0, false,
                                 { janus::kEvtWatchdog, 0x01 }));
    settle();
    CHECK(conn.pushValid());
    CHECK_EQ(conn.realButtonMask(), janus::kBtnRight);
    CHECK_EQ(conn.lastEvent(), janus::kEvtWatchdog);
    CHECK_EQ(conn.lastEventArg(), 1);

    /* 无关事件（USB 枚举变化）不能动缓存 */
    fake->push(janus::buildFrame(janus::kAsyncButton, 0, false,
                                 { janus::kBtnMiddle, 0 }));
    settle();
    CHECK(conn.pushValid());
    fake->push(janus::buildFrame(janus::kAsyncEvent, 0, false,
                                 { janus::kEvtUsbEnum, 1 }));
    settle();
    CHECK(conn.pushValid());
    CHECK_EQ(conn.realButtonMask(), janus::kBtnMiddle);
}

/**
 * [14] ★ 板子参数下发（"透传 / 8K 的调度"）：一组参数必须变成**那几条命令**。
 *
 * 为什么值得测：这些参数存在上位机（config.ini + 界面），板子自己不记得，
 * 所以"连上就下发一遍"是唯一让两边一致的手段。要是某条命令没发出去
 * （比如漏了 setRate），用户会看到"界面上是 8K、实际板子还在 1K"这种
 * **没有任何报错**的不一致 —— 正是这次审计反复遇到的那类缺陷。
 */
static void t14_boardSettingsArePushed()
{
    std::printf("  [14] ★ 板子参数下发：mode/pass/rate/smooth/timeout/kbdhold/identity 一条都不能少\n");

    auto holder = std::make_unique<FakeTransport>();
    FakeTransport* fake = holder.get();
    janus::TransportPtr tp(new ForwardTransport(fake));
    auto conn = std::make_unique<janus::JanusConnection>(std::move(tp));
    AutoBoard board(fake);
    auto drv = std::make_unique<mouse_driver::JanusDriver>(std::move(conn), false);
    CHECK(drv->isOpen());

    {
        const size_t start = fake->sentCount();
        mouse_driver::JanusBoardSettings defaults;
        CHECK(mouse_driver::applyBoardSettings(*drv, defaults));
        bool requestedClone = false;
        for (size_t i = start; i < fake->sentCount(); ++i) {
            const auto bytes = fake->sentAt(i);
            janus::Parser parser; janus::Frame response;
            parser.feed(bytes.data(), bytes.size());
            while (parser.pop(response)) {
                if (response.cmd == janus::kCmdSetIdentity && !response.payload.empty())
                    requestedClone = response.payload[0] == janus::kIdentClone;
            }
        }
        CHECK(requestedClone);
    }

    const size_t before = fake->sentCount();

    mouse_driver::JanusBoardSettings st;
    st.mode           = 1u;        /* 透传模式 */
    st.pass_mode      = 2u;        /* 只透传鼠标 */
    st.rate           = 3u;        /* 8K */
    st.smooth         = 0u;
    st.smooth_steps   = 4u;
    st.smooth_maxstep = 8u;
    st.inject_timeout = 500u;
    st.kbd_hold       = 2000u;
    st.identity_clone = false;

    CHECK(mouse_driver::applyBoardSettings(*drv, st));

    /* 把这一段发出去的帧逐条解析出来，核对命令码与载荷 */
    std::vector<janus::Frame> sent;
    for (size_t i = before; i < fake->sentCount(); ++i)
    {
        const auto bytes = fake->sentAt(i);
        janus::Parser p2; janus::Frame f;
        p2.feed(bytes.data(), bytes.size());
        while (p2.pop(f)) { sent.push_back(f); }
    }

    auto has = [&](uint8_t cmd) {
        for (const auto& f : sent) { if (f.cmd == cmd) { return true; } }
        return false;
    };

    CHECK(has(janus::kCmdSetMode));       /* ★ 工作模式（性能/透传）—— 漏了就等于模式永远切不过去 */
    CHECK(has(janus::kCmdSetPassMode));   /* 透传模式：键鼠是否透传 */
    CHECK(has(janus::kCmdSetRate));       /* 上报率：1K/2K/4K/8K */
    CHECK(has(janus::kCmdSetSmooth));     /* 轨迹细分 */
    CHECK(has(janus::kCmdSetTimeout));    /* 断连保护 */
    CHECK(has(janus::kCmdSetKbdHold));    /* 注入键盘卡键保护 */
    CHECK(has(janus::kCmdSetIdentity));   /* 身份策略（克隆 / 自带） */

    /* 逐条核对关键载荷（写错了在这里就红，而不是到板子上才发现） */
    {
        uint8_t mode = 0xFF, pass = 0xFF, rate = 0xFF, kbd_hi = 0xFF, kbd_lo = 0xFF, ident = 0xFF;
        for (const auto& f : sent)
        {
            if (f.cmd == janus::kCmdSetMode && !f.payload.empty())     { mode = f.payload[0]; }
            if (f.cmd == janus::kCmdSetPassMode && !f.payload.empty()) { pass = f.payload[0]; }
            if (f.cmd == janus::kCmdSetRate && !f.payload.empty())     { rate = f.payload[0]; }
            if (f.cmd == janus::kCmdSetKbdHold && f.payload.size() >= 2)
            { kbd_lo = f.payload[0]; kbd_hi = f.payload[1]; }
            if (f.cmd == janus::kCmdSetIdentity && !f.payload.empty()) { ident = f.payload[0]; }
        }
        CHECK_EQ(mode, 1);                    /* 透传模式 = 1（kModePassthrough） */
        CHECK_EQ(pass, 2);
        CHECK_EQ(rate, 3);
        CHECK_EQ(kbd_lo, static_cast<uint8_t>(2000u & 0xFFu));      /* 小端 */
        CHECK_EQ(kbd_hi, static_cast<uint8_t>(2000u >> 8));
        CHECK_EQ(ident, janus::kIdentLocal);   /* 不克隆 → 用自带身份 */
    }

    /* 克隆打开时必须真的带 kIdentClone 过去 */
    st.identity_clone = true;
    CHECK(mouse_driver::applyBoardSettings(*drv, st));
    {
        uint8_t ident = 0xFF;
        for (size_t i = before; i < fake->sentCount(); ++i)
        {
            const auto bytes = fake->sentAt(i);
            janus::Parser p2; janus::Frame f;
            p2.feed(bytes.data(), bytes.size());
            while (p2.pop(f))
            {
                if (f.cmd == janus::kCmdSetIdentity && !f.payload.empty()) { ident = f.payload[0]; }
            }
        }
        CHECK_EQ(ident, janus::kIdentClone);
    }

    /* ★ 板子没连上时必须老实返回 false（不能"装作下发成功"）——
     *   否则界面会显示"已下发"，而板子一个字节都没收到。
     *   这里用"空连接"构造（openUdp/openSerial 失败时走的就是这条路）。 */
    {
        mouse_driver::JanusDriver dead(nullptr, false);
        CHECK(!dead.isOpen());
        CHECK(!mouse_driver::applyBoardSettings(dead, st));
    }
}

/**
 * [15] ★ 查询类响应的序号回显：迟到的同类型响应不能满足新查询。
 *
 * 线上 SEQ 只有 7 位（128 次绕回），所以"上一次 RESP_STATS 迟到了"这件事
 * 光比命令码 / 比序号都可能误判。固件现在在 RESP_VERSION / RESP_STATS 的负载
 * 末尾回显请求序号，本层据此做严格匹配。
 *
 * 三种情形都要覆盖：
 *   · 带正确回显 → 成功
 *   · 带**错误**回显（模拟迟到的那一条）→ 必须等满超时
 *   · 不带回显（老固件）→ 退化为按命令码匹配，仍要成功
 */
static void t15_query_seq_echo()
{
    std::printf("  [15] ★ 查询响应序号回显：错回显的迟到响应不能被接受\n");

    /* ① 回显正确 → 成功 */
    {
        auto t = std::make_unique<FakeTransport>();
        FakeTransport* fake = t.get();
        janus::JanusConnection conn(std::move(t));
        fake->clearSent();

        std::thread board([fake]
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (std::chrono::steady_clock::now() < deadline)
            {
                const size_t n = fake->sentCount();
                for (size_t i = n; i > 0; --i)
                {
                    const auto sent = fake->sentAt(i - 1);
                    janus::Parser p; janus::Frame f;
                    p.feed(sent.data(), sent.size());
                    while (p.pop(f))
                    {
                        if (f.cmd != janus::kCmdGetStats) { continue; }
                        std::vector<uint8_t> pl(janus::kStatsLen, 0u);
                        pl.push_back(static_cast<uint8_t>(f.seq & janus::kSeqMask));  /* ★ 回显 */
                        fake->push(janus::buildFrame(janus::kRespStats, f.seq, false, pl));
                        return;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });

        janus::Frame reply;
        CHECK(conn.request(janus::kCmdGetStats, true, {}, janus::kRespStats, reply, 1000));
        CHECK_EQ(reply.payload.size(), janus::kStatsLen + janus::kSeqEchoLen);
        board.join();
    }

    /* ② 回显是**别人**的序号（模拟迟到的那一条）→ 必须超时失败 */
    {
        auto t = std::make_unique<FakeTransport>();
        FakeTransport* fake = t.get();
        janus::JanusConnection conn(std::move(t));
        fake->clearSent();

        /* 先把一条"回显错误"的响应塞进池子，再发查询 */
        std::thread board([fake]
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
            while (std::chrono::steady_clock::now() < deadline)
            {
                const size_t n = fake->sentCount();
                for (size_t i = n; i > 0; --i)
                {
                    const auto sent = fake->sentAt(i - 1);
                    janus::Parser p; janus::Frame f;
                    p.feed(sent.data(), sent.size());
                    while (p.pop(f))
                    {
                        if (f.cmd != janus::kCmdGetStats) { continue; }
                        std::vector<uint8_t> pl(janus::kStatsLen, 0u);
                        /* 故意回显一个**不同**的序号 */
                        pl.push_back(static_cast<uint8_t>((f.seq + 1u) & janus::kSeqMask));
                        fake->push(janus::buildFrame(janus::kRespStats, f.seq, false, pl));
                        return;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });

        const auto t0 = std::chrono::steady_clock::now();
        janus::Frame reply;
        const bool ok = conn.request(janus::kCmdGetStats, true, {}, janus::kRespStats, reply, 150);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0).count();
        CHECK(!ok);            /* ★ 回显对不上 → 不能当成本次响应 */
        CHECK(ms >= 120);
        board.join();
    }

    /* ③ 老固件（不带回显）→ 仍要成功，不能把兼容性弄丢 */
    {
        auto t = std::make_unique<FakeTransport>();
        FakeTransport* fake = t.get();
        janus::JanusConnection conn(std::move(t));
        fake->clearSent();

        std::thread board([fake]
        {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
            while (std::chrono::steady_clock::now() < deadline)
            {
                const size_t n = fake->sentCount();
                for (size_t i = n; i > 0; --i)
                {
                    const auto sent = fake->sentAt(i - 1);
                    janus::Parser p; janus::Frame f;
                    p.feed(sent.data(), sent.size());
                    while (p.pop(f))
                    {
                        if (f.cmd != janus::kCmdGetStats) { continue; }
                        std::vector<uint8_t> pl(janus::kStatsLen, 0u);   /* 老固件：不带回显 */
                        fake->push(janus::buildFrame(janus::kRespStats, f.seq, false, pl));
                        return;
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });

        janus::Frame reply;
        CHECK(conn.request(janus::kCmdGetStats, true, {}, janus::kRespStats, reply, 1000));
        CHECK_EQ(reply.payload.size(), janus::kStatsLen);
        board.join();
    }
}

/**
 * [16] ★ 新增能力的主机侧：诊断查询（三态/API 版本/拒因）与玩法型命令的组帧
 *
 * 为什么值得测：这些命令**固件侧已经有单测**了，但上位机要能正确组帧/解帧才有用 ——
 * 两边各写一遍最容易出现"命令码对、载荷顺序不对"这种只在实机上才发现的错。
 */
/**
 * [17] ★ 诊断查询也要用序号回显严格匹配（迟到的那一条不能被当成本次响应）
 *
 * 为什么值得单独测：连接层一开始只对 RESP_VERSION / RESP_STATS 做了严格匹配，
 * 新增的三态/单键/拒因响应**也带回了序号**，却仍按命令码匹配 ——
 * 于是"上一次查询的迟到响应"又能冒充本次结果。这是同一类问题的复发点。
 */
/**
 * [18] ★ 链路断过之后，缓存的"板子故障码"必须作废
 *
 * 为什么：故障码是**推送式**的。链路断过之后我们无法知道板子是否已经复位、
 * 故障是否清除；留着旧值会让界面一直显示一个早已不存在的故障。
 * 清成 0 是安全的 —— 板子在订阅时会主动推当前故障态（固件 cmd_sub_async）。
 */
/**
 * [19] ★ 设置类命令必须"要回执"：板子不认这条命令时，上位机必须能发现
 *
 * 场景：板子跑的是**老固件**，不认识 CMD_SET_MODE。命令默认是"发出去就算成功"
 * （瞄准路径要的语义），于是老固件收下后静默忽略，而上位机以为切过去了 ——
 * "界面说透传、板子还在性能模式"，两边不一致且没有任何提示。
 * 现在设置类命令走"要 ACK 再等回执"：没有回执就是失败，调用方能报给用户。
 */
static void t19_settingsNeedAck()
{
    std::printf("  [19] ★ 设置类命令带回执：板子不回 ACK 时必须判失败\n");

    /* ① 板子正常回 ACK → applyBoardSettings 必须成功 */
    {
        auto holder = std::make_unique<FakeTransport>();
        FakeTransport* fake = holder.get();
        janus::TransportPtr tp(new ForwardTransport(fake));
        auto conn = std::make_unique<janus::JanusConnection>(std::move(tp));
        AutoBoard board(fake);
        auto drv = std::make_unique<mouse_driver::JanusDriver>(std::move(conn), false);

        mouse_driver::JanusBoardSettings st;
        CHECK(mouse_driver::applyBoardSettings(*drv, st));
    }

    /* ② 板子**不回**任何回执（模拟老固件/链路坏）→ 必须判失败 */
    {
        auto holder = std::make_unique<FakeTransport>();
        FakeTransport* fake = holder.get();
        janus::TransportPtr tp(new ForwardTransport(fake));
        auto conn = std::make_unique<janus::JanusConnection>(std::move(tp));
        auto drv = std::make_unique<mouse_driver::JanusDriver>(std::move(conn), false);

        mouse_driver::JanusBoardSettings st;
        st.mode = 1u;
        /* 超时会被每条命令等满，所以这里只发一条、把超时压短 */
        const auto t0 = std::chrono::steady_clock::now();
        const bool ok = drv->setMode(1u);
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - t0).count();
        CHECK(!ok);                  /* ★ 没回执就是失败，不许"以为成功了" */
        CHECK(ms >= 250);            /* 等满了默认 300ms 超时 */
        (void)st;
    }
}

static void t18_faultCacheCleared()
{
    std::printf("  [18] ★ 断链后缓存的故障码必须清零（板子可能已经复位）\n");

    auto holder = std::make_unique<FakeTransport>();
    FakeTransport* fake = holder.get();
    janus::TransportPtr tp(new ForwardTransport(fake));
    janus::JanusConnection conn(std::move(tp));

    /* 先让板子报一条故障 */
    fake->push(janus::buildFrame(janus::kAsyncEvent, 0, false,
                                 { janus::kEvtFault, 0xE4u }));
    for (int i = 0; i < 200 && conn.boardFault() != 0xE4u; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK_EQ(conn.boardFault(), 0xE4u);

    /* 制造一次断链：用 FakeTransport 现成的"下一次读失败"接口
     * （失败路径会 clearPushCache()）。 */
    fake->failOnce();
    for (int i = 0; i < 200 && conn.boardFault() != 0u; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK_EQ(conn.boardFault(), 0u);             /* ★ 旧故障码必须作废 */
}

static void t17_diagSeqEcho()
{
    std::printf("  [17] ★ 诊断查询的序号回显：错回显的迟到响应必须被拒\n");

    struct Case { uint8_t cmd; uint8_t resp; size_t fieldLen; };
    /* 字段长度（不含回显）：按键三态 5 / 单键 1 / API 版本 3 */
    const Case cases[4] = {
        { janus::kCmdGetButtonSrc, janus::kRespButtonSrc, 5u },
        { janus::kCmdQueryKey,     janus::kRespKeyState,  1u },
        { janus::kCmdGetApiVersion, janus::kRespApiVersion, 3u },
        { janus::kCmdGetHidDiag, janus::kRespHidDiag, 60u },
    };

    for (const auto& c : cases)
    {
        /* ① 回显正确 → 必须成功 */
        {
            auto holder = std::make_unique<FakeTransport>();
            FakeTransport* fake = holder.get();
            janus::TransportPtr tp(new ForwardTransport(fake));
            janus::JanusConnection conn(std::move(tp));
            fake->clearSent();

            std::thread board([fake, &c]
            {
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                while (std::chrono::steady_clock::now() < deadline)
                {
                    const size_t n = fake->sentCount();
                    for (size_t i = n; i > 0; --i)
                    {
                        const auto sent = fake->sentAt(i - 1);
                        janus::Parser p; janus::Frame f;
                        p.feed(sent.data(), sent.size());
                        while (p.pop(f))
                        {
                            if (f.cmd != c.cmd) { continue; }
                            std::vector<uint8_t> pl(c.fieldLen, 0u);
                            pl.push_back(static_cast<uint8_t>(f.seq & janus::kSeqMask));
                            fake->push(janus::buildFrame(c.resp, f.seq, false, pl));
                            return;
                        }
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
            });

            janus::Frame reply;
            CHECK(conn.request(c.cmd, true, {}, c.resp, reply, 1000));
            board.join();
        }

        /* ② 回显是别人的（迟到的那一条）→ 必须超时 */
        {
            auto holder = std::make_unique<FakeTransport>();
            FakeTransport* fake = holder.get();
            janus::TransportPtr tp(new ForwardTransport(fake));
            janus::JanusConnection conn(std::move(tp));
            fake->clearSent();

            std::thread board([fake, &c]
            {
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
                while (std::chrono::steady_clock::now() < deadline)
                {
                    const size_t n = fake->sentCount();
                    for (size_t i = n; i > 0; --i)
                    {
                        const auto sent = fake->sentAt(i - 1);
                        janus::Parser p; janus::Frame f;
                        p.feed(sent.data(), sent.size());
                        while (p.pop(f))
                        {
                            if (f.cmd != c.cmd) { continue; }
                            std::vector<uint8_t> pl(c.fieldLen, 0u);
                            pl.push_back(static_cast<uint8_t>((f.seq + 1u) & janus::kSeqMask));
                            fake->push(janus::buildFrame(c.resp, f.seq, false, pl));
                            return;
                        }
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                }
            });

            janus::Frame reply;
            const auto t0 = std::chrono::steady_clock::now();
            const bool ok = conn.request(c.cmd, true, {}, c.resp, reply, 150);
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - t0).count();
            CHECK(!ok);                 /* ★ 不能被接受 */
            CHECK(ms >= 120);
            board.join();
        }
    }
}

static void t16_extraCommands()
{
    std::printf("  [16] ★ 三态查询 / API 版本 / 拒因 / 连点 / 连发 / 静默 / 多键 / 整帧\n");

    /* ★ 用与本文件其它用例一致的构造方式：JanusDriver 接裸的假传输 */
    auto holder = std::make_unique<FakeTransport>();
    FakeTransport* fake = holder.get();
    janus::TransportPtr tp(new ForwardTransport(fake));
    auto conn = std::make_unique<janus::JanusConnection>(std::move(tp));
    auto drv = std::make_unique<mouse_driver::JanusDriver>(std::move(conn), false);
    CHECK(drv->isOpen());

    /* ① 玩法型命令：只验"发得出去、载荷顺序对"（用 FakeTransport 抓发送字节） */
    fake->clearSent();
    CHECK(drv->clickScheduled(1u, 3u, 5u, 7u));
    CHECK(drv->turbo(2u, 8u));
    CHECK(drv->silentClick(10, -4, 1u, 6u));
    {
        const unsigned char keys[3] = { 0x04u, 0x05u, 0x06u };
        CHECK(drv->keyMulti(keys, 3u, 0x02u, 0u));
    }
    CHECK(drv->mouseRawFrame(0x05u, 11, -4, 1, 0, 0));

    /* 非法参数必须被挡住（不发出半截命令） */
    CHECK(!drv->clickScheduled(0u, 1u, 1u, 1u));
    CHECK(!drv->turbo(9u, 1u));
    CHECK(!drv->mouseRawFrame(0u, 99999, 0, 0, 0, 0));

    /* 逐条核对命令码与关键载荷 */
    {
        std::vector<janus::Frame> frames;
        for (size_t i = 0; i < fake->sentCount(); ++i)
        {
            const auto bytes = fake->sentAt(i);
            janus::Parser p2; janus::Frame f;
            p2.feed(bytes.data(), bytes.size());
            while (p2.pop(f)) { frames.push_back(f); }
        }
        auto find = [&](uint8_t cmd) -> const janus::Frame* {
            for (const auto& f : frames) { if (f.cmd == cmd) { return &f; } }
            return nullptr;
        };
        const janus::Frame* fs = find(janus::kCmdClickSched);
        CHECK(fs != nullptr);
        if (fs) { CHECK_EQ(fs->payload.size(), 6u); CHECK_EQ(fs->payload[0], 1); CHECK_EQ(fs->payload[1], 3); }

        const janus::Frame* ft = find(janus::kCmdTurbo);
        CHECK(ft != nullptr);
        if (ft) { CHECK_EQ(ft->payload.size(), 3u); CHECK_EQ(ft->payload[0], 2); }

        const janus::Frame* fk = find(janus::kCmdKeyMulti);
        CHECK(fk != nullptr);
        if (fk)
        {
            CHECK_EQ(fk->payload.size(), 6u);      /* n + mod + action + 3 键 */
            CHECK_EQ(fk->payload[0], 3);           /* n */
            CHECK_EQ(fk->payload[3], 0x04);        /* 第一个键 */
        }

        const janus::Frame* fr = find(janus::kCmdMouseRawFrame);
        CHECK(fr != nullptr);
        if (fr)
        {
            CHECK_EQ(fr->payload.size(), 8u);      /* ★ 固件要求 8 字节（写错过 9，被单测抓住） */
            CHECK_EQ(fr->payload[0], 0x05);        /* buttons */
            CHECK_EQ(fr->payload[1], 11);          /* x 低字节 */
        }
    }
}

static void t13_driverPhysicalReadAndMaskRelease()
{
    std::printf("  [13] ★ 驱动层：缓存未生效时回 -1（未知）、修饰键、析构解除屏蔽\n");

    /* FakeTransport 的生命周期由测试自己持有（ForwardTransport 只是转发壳），
     * 这样驱动析构之后还能读"它析构时发出去的那几帧"。 */
    auto holder = std::make_unique<FakeTransport>();
    FakeTransport* fake = holder.get();
    janus::TransportPtr tp(new ForwardTransport(fake));
    auto conn = std::make_unique<janus::JanusConnection>(std::move(tp));

    AutoBoard board(fake);      /* 构造函数里的 CMD_SUB_ASYNC 握手靠它应答 */
    auto drv = std::make_unique<mouse_driver::JanusDriver>(std::move(conn), false);
    CHECK(drv->isOpen());
    CHECK(drv->lastError().empty());        /* 订阅成功 → 不该有错误 */

    /* ① 缓存一次都没收到 → -1（未知），而不是 0（断言"没按下"） */
    CHECK_EQ(drv->physicalButtonPressed(1), -1);
    CHECK_EQ(drv->physicalKeyPressed(0x1A /* W */), -1);
    CHECK_EQ(drv->physicalKeyPressed(225 /* 左 Shift */), -1);

    /* ② 板子推一次：真实左键 + 左 Shift 修饰 + W */
    fake->push(janus::buildFrame(janus::kAsyncButton, 0, false,
                                 { janus::kBtnLeft, 0 }));
    fake->push(janus::buildFrame(janus::kAsyncKey, 0, false,
                                 { 0x02, 0x1A, 0, 0, 0, 0, 0 }));
    settle();
    CHECK_EQ(drv->physicalButtonPressed(1), 1);
    CHECK_EQ(drv->physicalButtonPressed(2), 0);
    CHECK_EQ(drv->physicalKeyPressed(0x1A), 1);
    CHECK_EQ(drv->physicalKeyPressed(0x04 /* A */), 0);
    /* ★ 修饰键走 ASYNC_KEY 的 mod 字节：225(左 Shift) → mod bit1 */
    CHECK_EQ(drv->physicalKeyPressed(225), 1);
    CHECK_EQ(drv->physicalKeyPressed(224 /* 左 Ctrl */), 0);

    /* ③ 断连之后又回到"未知"（热键链会因此回退到本机键盘判据） */
    fake->push(janus::buildFrame(janus::kAsyncEvent, 0, false,
                                 { janus::kEvtLinkDown, 0 }));
    settle();
    CHECK_EQ(drv->physicalButtonPressed(1), -1);
    CHECK_EQ(drv->physicalKeyPressed(0x1A), -1);

    /* ④ 析构必须解除本会话下发过的屏蔽（fire-and-forget），再停火 */
    CHECK(drv->maskPhysicalAxis(0, true));
    CHECK(drv->maskPhysicalButton(2, true));
    CHECK(drv->maskPhysicalKey(0x1A, true));
    settle(5);

    /* 解除掉的不能算"owned"，析构不应再发一次重复的解除 */
    CHECK(drv->maskPhysicalButton(2, false));

    fake->clearSent();
    drv.reset();                            /* ← 这里发解除 + 停火 */
    /* 板子线程还在跑也没关系：它只碰 fake（由 holder 持有，活到最后），
     * 不再有任何东西依赖已析构的连接。 */

    const auto all = sentFrames(fake);
    /* 本会话下发过、且**没有**显式解除的：轴 0、键 0x1A */
    CHECK(sentContains(all, janus::kCmdMaskAxis, 0, 0));        /* axis0 off */
    CHECK(sentContains(all, janus::kCmdMaskKey, 0x1A, 0));      /* key W off */
    /* 已经解除过的按钮 2 不该被重复解除 */
    CHECK(!sentContains(all, janus::kCmdMaskButton, 2, 0));
    /* 停火与键盘屏蔽解除照旧 */
    CHECK(sentContains(all, janus::kCmdPanic, -1, -1));
    CHECK(sentContains(all, janus::kCmdMaskKbdTime, 0, 0));
}

static void t20_buttonStateOrdering()
{
    auto holder=std::make_unique<FakeTransport>();auto* fake=holder.get();
    auto conn=std::make_unique<janus::JanusConnection>(janus::TransportPtr(new ForwardTransport(fake)));
    auto* connection=conn.get();AutoBoard board(fake);
    auto driver=std::make_unique<mouse_driver::JanusDriver>(std::move(conn),false);
    auto lastMask=[&](){
        const auto bytes=fake->sentAt(fake->sentCount()-1);janus::Parser parser;janus::Frame f;
        parser.feed(bytes.data(),bytes.size());CHECK(parser.pop(f));CHECK_EQ(f.cmd,janus::kCmdButtonAbs);
        return f.payload.empty()?255:f.payload[0];
    };
    CHECK(driver->mouseRawFrame(2,0,0,0,0,0));CHECK(driver->leftDown());CHECK_EQ(lastMask(),3);
    const auto epoch=connection->injectionEpoch();
    fake->push(janus::buildFrame(janus::kAsyncEvent,0,false,{janus::kEvtWatchdog,0}));
    const auto end=std::chrono::steady_clock::now()+std::chrono::milliseconds(300);
    while(connection->injectionEpoch()==epoch && std::chrono::steady_clock::now()<end)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(connection->injectionEpoch()!=epoch);
    CHECK(driver->leftDown());CHECK_EQ(lastMask(),1);
    std::thread left([&]{for(unsigned i=0;i<100;i++)driver->leftDown();});
    std::thread right([&]{for(unsigned i=0;i<100;i++)driver->rightDown();});
    left.join();right.join();CHECK_EQ(lastMask(),3);
    const auto guardEpoch=connection->injectionEpoch();
    fake->push(janus::buildFrame(janus::kAsyncButton,0,false,{0,1}));
    fake->push(janus::buildFrame(janus::kAsyncEvent,0,false,{janus::kEvtInjGuard,1}));
    const auto guardEnd=std::chrono::steady_clock::now()+std::chrono::milliseconds(300);
    while(connection->injectionEpoch()==guardEpoch && std::chrono::steady_clock::now()<guardEnd)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(driver->rightDown());CHECK_EQ(lastMask(),3);
    const auto releaseEpoch=connection->injectionEpoch();
    fake->push(janus::buildFrame(janus::kAsyncButton,0,false,{0,0}));
    fake->push(janus::buildFrame(janus::kAsyncEvent,0,false,{janus::kEvtInjGuard,2}));
    const auto releaseEnd=std::chrono::steady_clock::now()+std::chrono::milliseconds(300);
    while(connection->injectionEpoch()==releaseEpoch && std::chrono::steady_clock::now()<releaseEnd)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(driver->rightDown());CHECK_EQ(lastMask(),2);
    std::puts("PASS: raw absolute buttons share state, guard epochs prevent resurrection, concurrent button frames stay ordered");
}

static void t21_heldHotkeyAcrossIdleProtection()
{
    std::puts("  [21] Held mouse/keyboard hotkeys survive idle protection and repeated trigger rounds");
    for (const auto mode : {boss::AmFireMode::SmartContinuous, boss::AmFireMode::Burst}) {
        auto holder = std::make_unique<FakeTransport>();
        auto* fake = holder.get();
        auto conn = std::make_unique<janus::JanusConnection>(janus::TransportPtr(new ForwardTransport(fake)));
        auto* connection = conn.get();
        AutoBoard board(fake);
        mouse_driver::JanusDriver driver(std::move(conn), false);
        CHECK(driver.isOpen());
        fake->push(janus::buildFrame(janus::kAsyncEvent, 0, false, {janus::kEvtWatchdog, 0}));
        settle();
        CHECK_EQ(driver.physicalButtonPressed(2), -1); // No physical snapshot yet.
        CHECK_EQ(driver.physicalKeyPressed(0x1A), -1);
        // Exactly one physical press for the complete multi-target sequence.
        fake->push(janus::buildFrame(janus::kAsyncButton, 0, false, {janus::kBtnRight, 0}));
        fake->push(janus::buildFrame(janus::kAsyncKey, 0, false, {2, 0x1A, 0, 0, 0, 0, 0}));
        settle();
        boss::AmTriggerFsm trigger;
        trigger.configure(mode, 0);
        for (int round = 0; round < 3; ++round) {
            const int64_t now = 1000 + round * 1000;
            const bool held = driver.physicalButtonPressed(2) == 1 &&
                driver.physicalKeyPressed(0x1A) == 1 && driver.physicalKeyPressed(225) == 1;
            auto action = trigger.tick({true, held, round, now, true}, false, 0, 20, 20, 0, 0, 0, 0);
            CHECK(action.press_left && action.fired);
            if (action.press_left) CHECK(driver.leftDown());
            action = trigger.tick({false, held, round, now + 100, false}, false, 0, 20, 20, 0, 0, 0, 0);
            CHECK(action.release_left);
            if (action.release_left) CHECK(driver.leftUp());
            trigger.tick({false, held, round, now + 700, false}, false, 0, 20, 20, 0, 0, 0, 0);
            CHECK(!trigger.pressed());
            const auto epoch = connection->injectionEpoch();
            fake->push(janus::buildFrame(janus::kAsyncEvent, 0, false, {janus::kEvtWatchdog, 0}));
            settle();
            CHECK(connection->injectionEpoch() != epoch);
            CHECK(connection->pushValid());
            CHECK_EQ(driver.physicalButtonPressed(2), 1);
            CHECK_EQ(driver.physicalKeyPressed(0x1A), 1);
            CHECK_EQ(driver.physicalKeyPressed(225), 1);
            CHECK_EQ(connection->injButtonMask(), 0);
        }
        const auto sends = fake->sentCount();
        for (int i = 0; i < 100; ++i) CHECK_EQ(driver.physicalButtonPressed(2), 1);
        CHECK_EQ(fake->sentCount(), sends); // No polling, heartbeat or resubscribe I/O.
        fake->push(janus::buildFrame(janus::kAsyncButton, 0, false, {0, 0}));
        fake->push(janus::buildFrame(janus::kAsyncKey, 0, false, {0, 0, 0, 0, 0, 0, 0}));
        settle();
        CHECK_EQ(driver.physicalButtonPressed(2), 0);
        CHECK_EQ(driver.physicalKeyPressed(0x1A), 0);
        CHECK_EQ(driver.physicalKeyPressed(225), 0);
    }
}

static void t99_coalescedPushBurst()
{
    auto transport=std::make_unique<FakeTransport>();
    auto* fake=transport.get();
    janus::JanusConnection connection(std::move(transport));
    std::vector<uint8_t> burst;
    for(uint8_t i=0;i<40;i++){
        auto packet=janus::buildFrame(janus::kAsyncButton,i,false,{static_cast<uint8_t>(i&31),0});
        burst.insert(burst.end(),packet.begin(),packet.end());
    }
    fake->push(burst);
    const auto deadline=std::chrono::steady_clock::now()+std::chrono::milliseconds(300);
    while(connection.diag().asyncButton<40 && std::chrono::steady_clock::now()<deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK_EQ(connection.diag().asyncButton,40);
    CHECK_EQ(connection.realButtonMask(),39&31);
}

int main()
{
    std::printf("=== Janus 连接层 · 单元测试（假传输） ===\n");

    t1_asyncButtonCache();
    t2_asyncKeyCache();
    t3_noiseAndSplit();
    t4_requestReply();
    t5_requestTimeout();
    t6_nakWakes();
    t7_sendAndVerifyByParser();
    t8_subscription();
    t9_diag();
    t10_lifecycle();
    t99_coalescedPushBurst();
    t11_staleAckRejected();
    t11b_stale_reply_seq_collision();
    t12_pushValidityAndLinkDown();
    t13_driverPhysicalReadAndMaskRelease();
    t14_boardSettingsArePushed();
    t15_query_seq_echo();
    t16_extraCommands();
    t17_diagSeqEcho();
    t18_faultCacheCleared();
    t19_settingsNeedAck();
    t20_buttonStateOrdering();
    t21_heldHotkeyAcrossIdleProtection();

    std::printf("\n通过 %d 项，失败 %d 项  —— %s\n",
                g_pass, g_fail,
                (g_fail == 0) ? "\033[32m全部通过\033[0m" : "\033[31m有失败\033[0m");
    return (g_fail == 0) ? 0 : 1;
}
