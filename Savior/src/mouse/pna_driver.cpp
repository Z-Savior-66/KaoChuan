#define WIN32_LEAN_AND_MEAN
#include "pna_driver.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <thread>

namespace mouse_driver
{
namespace
{

// ── 轮询节奏 ──────────────────────────────────────────────────────────────
// P&A PRO 不会主动上报物理输入, 只能查询, 所以物理状态的新鲜度直接由这里的
// 查询频率决定。
//
// 代价必须说清楚: 这些查询和位移共用同一条串口链路。115200 下一条 .btns()
// (发 9 字节 + 收 3~4 字节) 约占 1.1ms 链路时间, .keys() 的响应行长约 50 字节,
// 约占 4.5ms。因为写入被 writeMutex_ 串行化, 查询写入期间瞄准线程想发的位移帧
// 要排队 —— 这是拿"物理回读可用"换来的延迟抖动。
//
// 因此: 想让回读更细/抖动更小, 把波特率调上去(1M 以上这些开销基本可以忽略)。
// 默认档位仍按官方上电默认的 115200。
constexpr int kPollIntervalMs = 8;      // 125Hz 查物理鼠标按键
constexpr int kKeysPollEvery = 4;       // 每 4 轮查一次物理键盘快照(~31Hz)

// ── 握手与查询超时 ────────────────────────────────────────────────────────
constexpr int kHandshakeTimeoutMs = 1000;
constexpr int kButtonsQueryTimeoutMs = 60;
constexpr int kKeysQueryTimeoutMs = 150;

// ── 波特率切换 ────────────────────────────────────────────────────────────
// 官方口径: .baud(rate) 的响应在原速率上发出、设备确认后约 0.5 秒才真正切过去;
// 主机改完速率必须完成一次【有效通信】才算确认(乱码/残帧/错误命令都不算);
// 15 秒内没有成功通信, 设备会自动回退到 115200。
constexpr int kBaudSwitchSettleMs = 600;   // 等设备把速率切过去(官方说约 0.5 秒)
constexpr int kBaudConfirmTimeoutMs = 400; // 切速后每轮确认的超时
constexpr int kBaudConfirmRounds = 3;      // 确认重试轮数, 仍远在 15 秒回退窗口内
constexpr int kBaudSwitchAttempts = 2;     // 整轮切速的重试次数
// 115200 上的首探用短超时: 设备若停在上次的高速档, 这个速率上什么都不会来。
constexpr int kDefaultRateProbeMs = 400;
// 打开端口后先静一下再通信(官方流程: 打开串口后稍等再发命令)。
constexpr int kPortSettleMs = 100;

// Windows 错误码的可读后缀。必须在失败调用之后【立刻】调用(内部会读 GetLastError)。
std::string winErrorSuffix()
{
    const DWORD code = GetLastError();
    std::string out = u8" (错误码 " + std::to_string(code);
    char* text = nullptr;
    const DWORD count = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        reinterpret_cast<char*>(&text), 0, nullptr);
    if (count != 0 && text != nullptr)
    {
        std::string message(text, count);
        while (!message.empty() &&
               (message.back() == '\r' || message.back() == '\n' || message.back() == ' '))
            message.pop_back();
        if (!message.empty()) out += u8": " + message;
    }
    if (text != nullptr) LocalFree(text);
    out += ")";
    return out;
}

// ── 键盘 tap ──────────────────────────────────────────────────────────────
// 官方 .press() 的 hold_ms 范围是 1..5000, 这里沿用同一边界。
constexpr int kMinTapHoldMs = 1;
constexpr int kMaxTapHoldMs = 5000;

// ── 安全释放 ──────────────────────────────────────────────────────────────
// .release(ms) 是设备侧的超时保护: 到点释放按键、清空注入状态。官方允许
// 500..300000, 这里取上限并周期性续期 —— 程序崩了没人续, 设备最多 5 分钟后
// 自己把所有注入状态清干净, 不会留下一直按住的键。
constexpr int kReleaseWindowMs = 300000;
constexpr int kReleaseRefreshMs = 60000;

// 慢写日志阈值(与 Ferrum 后端一致的口径)。
constexpr int kSlowWriteLogMs = 10;

// ── 串口收发(overlapped 优先, 失败退回同步) ───────────────────────────────
bool finishPending(HANDLE serial, OVERLAPPED& operation, DWORD& transferred,
                   DWORD waitMs)
{
    const DWORD wait = WaitForSingleObject(operation.hEvent, waitMs);
    if (wait == WAIT_OBJECT_0)
        return GetOverlappedResult(serial, &operation, &transferred, FALSE) != 0;
    CancelIoEx(serial, &operation);
    // OVERLAPPED 与缓冲区在取消真正完成前都不能失效 —— 虚拟串口驱动有时回得很慢。
    return GetOverlappedResult(serial, &operation, &transferred, TRUE) != 0;
}

bool writeSerial(HANDLE serial, bool overlapped, const char* data, DWORD size,
                 DWORD& written, std::chrono::steady_clock::time_point& submittedAt)
{
    written = 0;
    if (!overlapped)
    {
        const bool okay = WriteFile(serial, data, size, &written, nullptr) != 0;
        submittedAt = std::chrono::steady_clock::now();
        // 【只】检查主机侧写入字节数。写失败/超时不代表设备没执行 —— 官方明确
        // 要求不要自动重发位移/滚轮/点击这类有累计效果的命令。
        return okay && written == size;
    }
    OVERLAPPED operation{};
    operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!operation.hEvent) return false;
    const BOOL started = WriteFile(serial, data, size, &written, &operation);
    const DWORD error = started ? ERROR_SUCCESS : GetLastError();
    submittedAt = std::chrono::steady_clock::now();
    const bool okay = started || (error == ERROR_IO_PENDING &&
        finishPending(serial, operation, written, 150));
    CloseHandle(operation.hEvent);
    return okay && written == size;
}

bool readAvailable(HANDLE serial, bool overlapped, char* data, DWORD capacity, DWORD& count)
{
    count = 0;
    // openPort configures immediate reads. Some virtual COM drivers report an
    // empty cbInQue even when ReadFile can already deliver the response.
    if (!overlapped) return ReadFile(serial, data, capacity, &count, nullptr) != 0;
    OVERLAPPED operation{};
    operation.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!operation.hEvent) return false;
    const BOOL started = ReadFile(serial, data, capacity, &count, &operation);
    const DWORD error = started ? ERROR_SUCCESS : GetLastError();
    const bool okay = started || (error == ERROR_IO_PENDING &&
        finishPending(serial, operation, count, 20));
    const DWORD completionError = okay ? ERROR_SUCCESS : GetLastError();
    CloseHandle(operation.hEvent);
    return okay || (error == ERROR_IO_PENDING && completionError == ERROR_OPERATION_ABORTED);
}

} // namespace

PnaDriver::PnaDriver(const std::string& port, unsigned int baud)
{
    if (port.empty())
    {
        noteError(u8"[PNA] 未配置串口; 控制通道是设备上独立的 USB 串口(需要 CH347 驱动)");
        return;
    }
    if (baud == 0) baud = pna_protocol::kBaudDefault;
    // 只支持公开的六档。别的值设备会回 ERR baud_unsupported —— 与其连上再失败,
    // 不如在这里就说清楚。
    if (!pna_protocol::isSupportedBaud(baud))
    {
        noteError(u8"[PNA] 不支持的波特率 " + std::to_string(baud) +
                  u8"; 可选: 115200 / 500000 / 1000000 / 2000000 / 4000000 / 8000000");
        return;
    }
    desiredBaud_ = baud;
    port_ = port;

    // ★ 官方流程: 正常连接【从默认 115200 开始】, 需要更高带宽时再按 .baud(rate)
    //   握手切速。不能直接按配置速率打开串口 —— 切速不跨设备重启保存, 设备上电
    //   一定在 115200, 按别的速率打开只会收到乱码(表现形式就是"明明选了 1M/8M
    //   却收不到 .version()")。
    //
    //   先探 115200 用一个较短超时: 设备若还停在上次会话的高速档(上次退出没还原,
    //   比如程序崩了), 这个速率上不会有任何回应; 那时再用配置速率探一次。
    std::string error;
    unsigned int linked = pna_protocol::kBaudDefault;
    const int probeTimeout = desiredBaud_ == pna_protocol::kBaudDefault ? kHandshakeTimeoutMs : kDefaultRateProbeMs;
    if (!connectAt(pna_protocol::kBaudDefault, probeTimeout, error))
    {
        if (desiredBaud_ == pna_protocol::kBaudDefault)
        {
            noteError(error);
            closePort();
            return;
        }
        // 115200 没探通: 设备可能还停在上次会话的速率上, 用配置速率再探一次。
        closePort();
        if (!connectAt(desiredBaud_, kHandshakeTimeoutMs, error))
        {
            noteError(u8"[PNA] 115200 与 " + std::to_string(desiredBaud_) +
                      u8" 两个速率都收不到 .version(); 核对串口/CH347 驱动, "
                      u8"拔插一次设备让它回到上电默认的 115200");
            closePort();
            return;
        }
        // 探到了: 设备本来就停在目标速率, 不需要再切。
        std::cerr << "[PNA] 115200 无响应, 设备仍停在 " << desiredBaud_
                  << " bps(上次会话未还原); 直接按该速率连接" << std::endl;
        linked = desiredBaud_;
    }
    activeBaud_ = linked;

    // 目标速率与当前生效速率不一致 -> 走官方的切速握手。切不过去就判定"打不开",
    // 不静默按 115200 连上: 用户选高速档是为了把物理回读的抖动压下去, 悄悄降级
    // 比连不上更难排查。
    if (linked != desiredBaud_)
    {
        if (!switchBaudRate(desiredBaud_, error))
        {
            noteError(error);
            closePort();
            return;
        }
        activeBaud_ = desiredBaud_;
    }
    // 日志里留一行"实际生效速率"。上机验证切速时, 这行比界面更直接: 配置里选了什么
    // 不代表链路就跑在什么速率上。以设备 .baud() 的回答为准 —— 它比"我们以为切到了
    // 多少"更硬。这条命令拿不到有效回应(老固件不认/响应异常)只记日志, 不阻断连接。
    {
        std::string reported;
        pna_protocol::BaudResponse response;
        if (query(pna_protocol::baudQueryCommand(), reported, kHandshakeTimeoutMs) &&
            pna_protocol::parseBaudResponse(reported, response))
        {
            std::cerr << "[PNA] 链路速率 " << response.rate
                      << " bps(.baud() 确认)" << std::endl;
        }
        else
        {
            std::cerr << "[PNA] 链路速率 " << activeBaud_.load()
                      << " bps(.baud() 未确认)" << std::endl;
        }
    }

    // .info() 只用于显示: 固件版本间可能增删字段, 拿不到也不阻断连接。
    std::string info;
    if (query(pna_protocol::infoCommand(), info, kHandshakeTimeoutMs) &&
        !pna_protocol::isErrorResponse(info))
    {
        std::cerr << "[PNA] .info() = " << info << std::endl;
    }

    // ★ 控制命令前必须进 debug_control, 否则输入命令一律回 ERR app=-10。
    //   拿不到控制模式就当作"打不开", 而不是"连上了却按不动"。
    std::string mode;
    if (!query(pna_protocol::modeCommand(pna_protocol::run_mode::kDebugControl),
               mode, kHandshakeTimeoutMs))
    {
        noteError(u8"[PNA] .mode(1) 无响应, 无法进入控制模式");
        closePort();
        return;
    }
    if (!pna_protocol::isDebugControl(mode))
    {
        noteError(u8"[PNA] 没能进入控制模式(.mode(1) 回: \"" + mode + u8"\")");
        closePort();
        return;
    }

    // 进控制模式后再查一次 .status() 打印概况，避免日志里显示成 passthrough 引起误解。
    std::string status;
    if (query(pna_protocol::statusCommand(), status, kHandshakeTimeoutMs) &&
        !pna_protocol::isErrorResponse(status))
    {
        std::cerr << "[PNA] .status() = " << status << std::endl;
    }

    lastReleaseRefresh_ = std::chrono::steady_clock::now();
    // 控制模式一进来就挂上设备侧的超时释放; 轮询线程负责续期。
    send(pna_protocol::releaseCommand(kReleaseWindowMs));
    poller_ = std::thread(&PnaDriver::pollLoop, this);
}

PnaDriver::~PnaDriver()
{
    // 先把自己的屏蔽收回 —— 屏蔽是设备侧的持久状态, 不管就等于给用户留一个
    // "某个键永远按不出来" 的坑。
    if (isOpen())
    {
        for (int b = 1; b <= 5; ++b)
            if (ownedButtonMasks_[b]) maskPhysicalButton(b, false);
        for (int a = 0; a < 2; ++a)
            if (ownedAxisMasks_[a]) maskPhysicalAxis(a, false);
        for (int k = 1; k < 256; ++k)
            if (ownedKeyMasks_[k]) maskPhysicalKey(k, false);
    }

    // 查询线程先停: 否则它的查询/读响应会和下面的收尾命令抢同一对锁与缓冲区。
    stop_ = true;
    if (poller_.joinable()) poller_.join();

    if (isOpen())
    {
        // 官方给的收尾顺序: 清鼠标注入 -> 清键盘注入 -> 解屏蔽。
        send(pna_protocol::buttonsCommand(0));
        if (typedAnything_.load()) send(pna_protocol::kbdInitCommand());
        send(pna_protocol::unlockAllCommand());
        // 回到默认透明透传, 本次软件控制结束。
        // 刻意【不】撤销 .release() 的定时器: 没有取消命令, 而留着它正好是
        // 程序退出后最后一道"别把键卡住"的保险, 到点设备自己会清干净。
        send(pna_protocol::modeCommand(pna_protocol::run_mode::kPassthrough));
    }

    closePort();
}

// ── 诊断 ──────────────────────────────────────────────────────────────────
void PnaDriver::noteError(const std::string& text)
{
    std::lock_guard<std::mutex> lock(errorMutex_);
    error_ = text;
}

void PnaDriver::noteRuntimeFailure(const std::string& response)
{
    noteError(u8"[PNA] 设备拒绝命令: " + response);
    // 设备明确回 ERR 时可能每次都回, 限流一下别把日志刷爆。
    static std::atomic<long long> lastLogMs{ 0 };
    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    auto last = lastLogMs.load();
    if (nowMs - last >= 1000 && lastLogMs.compare_exchange_strong(last, nowMs))
        std::cerr << "[PNA] " << response << std::endl;
}

std::string PnaDriver::lastError() const
{
    std::lock_guard<std::mutex> lock(errorMutex_);
    if (!error_.empty()) return error_;
    return isOpen() ? std::string(u8"[PNA] 已连接(debug_control)")
                    : std::string(u8"[PNA] 串口未打开或设备未响应");
}

std::string PnaDriver::firmwareVersion() const
{
    std::lock_guard<std::mutex> lock(infoMutex_);
    return version_;
}

// ── 链路 ──────────────────────────────────────────────────────────────────
bool PnaDriver::writeRaw(const void* data, size_t size)
{
    if (!isOpen() || serial_ == INVALID_HANDLE_VALUE || size == 0) return false;
    const auto queuedAt = std::chrono::steady_clock::now();
    std::lock_guard<std::mutex> lock(writeMutex_);
    const auto writeAt = std::chrono::steady_clock::now();
    DWORD written = 0;
    auto submittedAt = writeAt;
    const bool okay = writeSerial(serial_, overlapped_, static_cast<const char*>(data),
                                  static_cast<DWORD>(size), written, submittedAt);
    const auto doneAt = std::chrono::steady_clock::now();
    const auto writeMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        doneAt - writeAt).count();
    if (writeMs >= kSlowWriteLogMs)
    {
        const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            doneAt.time_since_epoch()).count();
        static std::atomic<long long> lastSlowLogMs{ 0 };
        auto lastMs = lastSlowLogMs.load();
        if (nowMs - lastMs >= 1000 && lastSlowLogMs.compare_exchange_strong(lastMs, nowMs))
            std::cerr << "[PNA] Slow serial write: lock="
                      << std::chrono::duration_cast<std::chrono::milliseconds>(
                             writeAt - queuedAt).count()
                      << "ms, write=" << writeMs
                      << "ms, mode=" << (overlapped_ ? "overlapped" : "synchronous")
                      << std::endl;
    }
    if (!okay)
    {
        open_ = false;
        noteError(u8"[PNA] 串口写入失败/不完整(设备可能已掉线)");
    }
    return okay;
}

bool PnaDriver::send(const std::string& command)
{
    if (command.empty()) return false;
    if (command.size() > pna_protocol::kMaxTextCommandBytes)
    {
        noteError(u8"[PNA] 命令超过 160 字节上限, 已拒绝");
        return false;
    }
    // 成功时设备保持静默, 所以这里能确认的只有"整条命令完整进了串口"。
    const std::string wire = command + "\r\n";
    return writeRaw(wire.data(), wire.size());
}

bool PnaDriver::query(const std::string& command, std::string& response, int timeoutMs)
{
    response.clear();
    if (!isOpen()) return false;
    // 查询必须独占: 响应行不带请求标识, 两个查询交错就会各读走对方的响应。
    std::lock_guard<std::mutex> lock(queryMutex_);
    if (!send(command)) return false;

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeoutMs);
    pna_protocol::ReplyLine reply;
    while (std::chrono::steady_clock::now() < deadline)
    {
        char data[128];
        DWORD count = 0;
        if (!readAvailable(serial_, overlapped_, data, sizeof(data), count))
        {
            open_ = false;
            noteError(u8"[PNA] 串口读失败(设备可能已掉线)");
            return false;
        }
        if (count == 0)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            continue;
        }
        for (DWORD i = 0; i < count; ++i) {
            if (reply.feed(data[i], command, response)) return true;
        }
    }
    // 超时【不】写 error_: 轮询线程每 8ms 就查一次, 偶发丢一次响应不该被当成
    // 设备故障挂在 lastError() 上误导排障。真正的 I/O 失败由 writeRaw/读失败上报。
    return false;
}

// ── 建链与切速 ────────────────────────────────────────────────────────────
bool PnaDriver::openPort(unsigned int rate, std::string& error)
{
    const std::string path = portPath();
    serial_ = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED,
                          nullptr);
    overlapped_ = serial_ != INVALID_HANDLE_VALUE;
    if (!overlapped_)
        serial_ = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (serial_ == INVALID_HANDLE_VALUE)
    {
        error = u8"[PNA] 打不开串口 " + portPath() +
                u8" (核对设备管理器里的端口号; 没有出现端口时先装沁恒 CH347 驱动)";
        return false;
    }

    DCB dcb{};
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(serial_, &dcb))
    {
        error = u8"[PNA] GetCommState 失败" + winErrorSuffix();
        closePort();
        return false;
    }
    dcb.BaudRate = rate;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    dcb.fTXContinueOnXoff = TRUE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fAbortOnError = FALSE;
    // 官方建议: 打开串口时保持 DTR 与 RTS 为低电平, 否则连接可能不稳定。
    // 这一点与 Ferrum 后端(它是 ENABLE)正好相反, 别照抄那边。
    dcb.fDtrControl = DTR_CONTROL_DISABLE;
    dcb.fRtsControl = RTS_CONTROL_DISABLE;
    if (!SetCommState(serial_, &dcb))
    {
        // 主机侧串口驱动不接受这个速率(有些 CH347 驱动/固件到不了 8M)。这里必须把
        // 速率和 Win32 错误码一起报出来, 否则会被误读成"设备不支持"。
        const std::string why = winErrorSuffix();
        error = u8"[PNA] 主机串口驱动不接受 " + std::to_string(rate) + u8" bps" + why +
                u8"; 换一档(500000/1000000/2000000/4000000)或更新 CH347 驱动";
        closePort();
        return false;
    }
    // DCB 之外再显式拉低一次: 有些 USB 串口驱动在 SetCommState 时不会立刻改线序。
    EscapeCommFunction(serial_, CLRDTR);
    EscapeCommFunction(serial_, CLRRTS);

    COMMTIMEOUTS timeouts{};
    // 只轮询已到达的字节: 让读端永远不长时间占着 USB 桥, 免得挡住位移写入。
    timeouts.ReadIntervalTimeout = MAXDWORD;
    timeouts.ReadTotalTimeoutMultiplier = 0;
    timeouts.ReadTotalTimeoutConstant = 0;
    timeouts.WriteTotalTimeoutConstant = 100;
    if (!SetCommTimeouts(serial_, &timeouts))
    {
        error = u8"[PNA] SetCommTimeouts 失败" + winErrorSuffix();
        closePort();
        return false;
    }
    SetupComm(serial_, 4096, 4096);

    open_ = true;
    // 官方流程: 打开串口后稍等再通信。等待期间可能已经堆了上电噪声, 所以要清缓冲。
    std::this_thread::sleep_for(std::chrono::milliseconds(kPortSettleMs));
    PurgeComm(serial_, PURGE_RXCLEAR | PURGE_TXCLEAR);
    return true;
}

void PnaDriver::closePort()
{
    open_ = false;
    overlapped_ = false;
    if (serial_ != INVALID_HANDLE_VALUE)
    {
        CloseHandle(serial_);
        serial_ = INVALID_HANDLE_VALUE;
    }
}

std::string PnaDriver::portPath() const
{
    return port_.rfind("\\\\.\\", 0) == 0 ? port_ : "\\\\.\\" + port_;
}

// .version() 探针。它同时是【身份闸门】: 能按 P&A 的格式应答, 才说明这个串口上
// 确实是一台 P&A 设备, 而不是"串口打开了但对面是别的东西"。
PnaDriver::VersionProbe PnaDriver::probeVersion(int timeoutMs, std::string& version)
{
    if (!query(pna_protocol::versionCommand(), version, timeoutMs))
        return VersionProbe::kNoResponse;
    if (pna_protocol::isErrorResponse(version))
        return VersionProbe::kRejected;
    // 官方示例回 "v1.0"。放宽到"v/V 开头或纯数字"即可 —— 既挡住怪异响应, 又不至于
    // 因固件改了前缀就把真设备挡在门外。
    const bool looksLikeVersion = !version.empty() &&
        ((version[0] == 'v' || version[0] == 'V') ||
         (version[0] >= '0' && version[0] <= '9'));
    if (looksLikeVersion) return VersionProbe::kOk;
    // The public API treats firmware identifiers as opaque. For a new naming
    // scheme, confirm the product and version against the documented fields.
    std::string info;
    if (!version.empty() && query(pna_protocol::infoCommand(), info, timeoutMs) &&
        pna_protocol::matchesVersionInfo(info, version)) return VersionProbe::kOk;
    return VersionProbe::kNotPna;
}

// 打开端口 + 身份闸门。error 只在失败时被写。
bool PnaDriver::connectAt(unsigned int rate, int versionTimeoutMs, std::string& error)
{
    if (!openPort(rate, error)) return false;

    std::string version;
    switch (probeVersion(versionTimeoutMs, version))
    {
    case VersionProbe::kOk:
        break;
    case VersionProbe::kNoResponse:
        error = u8"[PNA] 按 " + std::to_string(rate) +
                u8" bps 收不到 .version(); 核对端口/DTR/RTS/CH347 驱动, "
                u8"并确认设备就停在那个速率上";
        return false;
    case VersionProbe::kRejected:
        error = u8"[PNA] 设备拒绝 .version(): " + version;
        return false;
    case VersionProbe::kNotPna:
        error = u8"[PNA] 串口有响应但不是 P&A 版本格式: \"" + version +
                u8"\" (可能选错了端口)";
        return false;
    }

    std::lock_guard<std::mutex> lock(infoMutex_);
    version_ = version;
    return true;
}

// 主机侧改速率。只动 BaudRate —— DTR/RTS、8N1、超时都保持 openPort 时定下的值。
bool PnaDriver::applyHostBaud(unsigned int rate, std::string& error)
{
    if (serial_ == INVALID_HANDLE_VALUE) return false;
    DCB dcb{};
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(serial_, &dcb))
    {
        error = u8"[PNA] GetCommState 失败" + winErrorSuffix();
        return false;
    }
    dcb.BaudRate = rate;
    if (!SetCommState(serial_, &dcb))
    {
        const std::string why = winErrorSuffix();
        error = u8"[PNA] 主机串口驱动不接受 " + std::to_string(rate) + u8" bps" + why +
                u8"; 换一档(500000/1000000/2000000/4000000)或更新 CH347 驱动";
        return false;
    }
    // 速率变了, 收发缓冲里的旧字节(旧速率的残帧)必须丢掉。
    PurgeComm(serial_, PURGE_RXCLEAR | PURGE_TXCLEAR);
    return true;
}

// 官方的波特率握手:
//   .baud(rate) → "rate switching"(响应仍在【原速率】上发出)
//   → 等约 0.5 秒设备切过去
//   → 主机同步改速率
//   → 用 .version() 完成一次有效通信来确认(乱码/残帧不算确认)
// 15 秒内没有成功通信, 设备会自动回退到 115200 —— 所以确认必须在这个窗口内做完,
// 且不能把别的命令插进来。
bool PnaDriver::switchBaudRate(unsigned int desired, std::string& error)
{
    // 先只验证【主机侧】能不能配到这个速率, 还没跟设备说任何事。
    // 顺序很重要: 主机配不了就根本不该下发切速请求 —— 否则设备会切到主机跟不上
    // 的档位, 白白等 15 秒自动回退, 而用户看到的却是"设备不支持"。
    if (!applyHostBaud(desired, error)) return false;
    // 立刻退回原速率(这中间不发送任何字节, 设备侧还不知道我们要切速)。
    // 返回值要保留, 所以不能用发完既弃的临时 error。
    {
        std::string revertError;
        if (!applyHostBaud(activeBaud_.load(), revertError))
        {
            error = revertError;
            return false;
        }
    }

    for (int attempt = 1; attempt <= kBaudSwitchAttempts; ++attempt)
    {
        if (attempt > 1)
        {
            // 上一轮没确认成功: 先把主机侧退回原速率再重来一遍, 免得两边速率错开。
            if (!applyHostBaud(activeBaud_.load(), error)) return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }

        std::string ack;
        if (!query(pna_protocol::baudCommand(desired), ack, kHandshakeTimeoutMs))
        {
            error = u8"[PNA] .baud(" + std::to_string(desired) +
                    u8") 无响应; 设备可能正忙(升级/其它工具占着串口)";
            continue;
        }
        // 明确被拒(ERR baud_busy / baud_unsupported)重试没有意义, 直接报出来。
        if (pna_protocol::isErrorResponse(ack))
        {
            error = u8"[PNA] 设备拒绝了速率切换 .baud(" + std::to_string(desired) +
                    u8"): " + ack;
            return false;
        }
        pna_protocol::BaudResponse accepted;
        if (!pna_protocol::parseBaudResponse(ack, accepted) ||
            accepted.rate != desired || !accepted.switching)
        {
            error = u8"[PNA] .baud(" + std::to_string(desired) +
                    u8") 的回执不是预期的 \"<rate> switching\": \"" + ack + u8"\"";
            return false;
        }

        // 官方: 设备确认后约 0.5 秒切到新速率。这期间不要发别的命令。
        std::this_thread::sleep_for(std::chrono::milliseconds(kBaudSwitchSettleMs));
        if (!applyHostBaud(desired, error))
        {
            // 设备马上会切到新速率, 而主机切不过去: 15 秒后设备自己回退 115200。
            error += u8"; 设备将在 15 秒内自动回退到 115200";
            return false;
        }

        // 确认: 必须有一次【有效通信】。查询超时/乱码都不算, 所以多试几轮。
        for (int round = 0; round < kBaudConfirmRounds; ++round)
        {
            std::string version;
            if (probeVersion(kBaudConfirmTimeoutMs, version) == VersionProbe::kOk)
            {
                // 确认成功: 顺便把版本刷新一遍(切速前那次是探针读到的)。
                std::lock_guard<std::mutex> lock(infoMutex_);
                version_ = version;
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
        }
        // 主机侧"配成功"不等于真的跑在那个速率上: 有些 USB 串口驱动会把不支持的值
        // 悄悄取整。这种失败只能靠"切速后收不到有效响应"暴露出来, 所以提示里要写清
        // 该往哪查。
        error = u8"[PNA] 已发出 .baud(" + std::to_string(desired) +
                u8") 但切速后收不到有效响应(设备会在 15 秒内回退到 115200); "
                u8"主机侧串口驱动可能没有真正跑到这个速率, 试低一档";
    }
    return false;
}

// ── 注入 ──────────────────────────────────────────────────────────────────
bool PnaDriver::move(int dx, int dy)
{
    if (!isOpen()) return false;
    // 热路径走 Compact Binary MOVE(0x02): 14 字节、无 \r\n、dx/dy 是完整 i32。
    // 文本 .move() 与 INPUT 帧都做不到这个参数宽度, 且二进制少一层 ASCII 解析。
    uint8_t frame[pna_protocol::kMaxFrameBytes];
    const size_t size = pna_protocol::buildMoveFrame(
        static_cast<int32_t>(dx), static_cast<int32_t>(dy), nextSeq(),
        frame, sizeof(frame));
    return size != 0 && writeRaw(frame, size);
}

bool PnaDriver::wheel(int delta)
{
    if (!isOpen()) return false;
    // 滚轮是低频动作, 故意用【文本】命令: 文本通道上失败会回 "ERR ..."
    // (错误类别/代码见官方文档), 日志里看得见; 而 Compact Binary 帧对不支持的
    // 分量是【静默忽略】的, 打了没反应也查不出原因。
    return send(pna_protocol::wheelTextCommand(static_cast<int32_t>(delta)));
}

bool PnaDriver::button(int b, bool down)
{
    if (!isOpen()) return false;
    // 用 .left(1)/.left(0) 这类【单键】命令而不是 .buttons(mask):
    // .buttons(mask) 是整组覆盖, 需要自己维护全量掩码, 一旦算错就会把别的键
    // 一起按下或松开。
    const std::string command = pna_protocol::mouseButtonCommand(b, down);
    if (command.empty()) return false;
    return send(command);
}

bool PnaDriver::tapKey(int hidKey, int holdMs, int modifiers)
{
    if (!isOpen() || !pna_protocol::isValidKeyCode(hidKey)) return false;

    // 不用异步的 .press(key, hold_ms): 它在设备侧只有一个释放定时器, 换键会先
    // 把旧键放掉, 并发 tap 会互相打架。这里主机侧定时 down/sleep/up, 语义确定,
    // 与 Ferrum / KMBoxNet 两个后端一致(调用方拿 directSend()==false 负责不在
    // 瞄准线程上调用它)。
    const auto mods = pna_protocol::modifierKeys(modifiers);
    bool okay = true;
    for (int mod : mods)
        if (!keyDown(mod)) okay = false;

    if (okay)
    {
        if (send(pna_protocol::keyCommand(hidKey, true)))
        {
            const int hold = std::clamp(holdMs, kMinTapHoldMs, kMaxTapHoldMs);
            std::this_thread::sleep_for(std::chrono::milliseconds(hold));
            if (!keyUp(hidKey)) okay = false;
        }
        else
        {
            okay = false;
        }
    }

    // 修饰键反序释放(与按下的低位->高位相反), 失败也要尽力恢复, 别留卡住的 Ctrl。
    for (auto it = mods.rbegin(); it != mods.rend(); ++it)
        keyUp(*it);
    return okay;
}

bool PnaDriver::keyDown(int hid)
{
    if (!isOpen()) return false;
    const std::string command = pna_protocol::keyCommand(hid, true);
    if (command.empty()) return false;
    if (send(command))
    {
        typedAnything_ = true;
        return true;
    }
    return false;
}

bool PnaDriver::keyUp(int hid)
{
    if (!isOpen()) return false;
    const std::string command = pna_protocol::keyCommand(hid, false);
    if (command.empty()) return false;
    return send(command);
}

// ── 物理输入屏蔽 ──────────────────────────────────────────────────────────
// 以下三个 setter 都会碰到 owned*Masks_ 这几张普通数组, 而调用方来自两条持不同
// 锁的路径(见 pna_driver.h 的说明), 所以统一用 maskMutex_ 串起来。
bool PnaDriver::maskPhysicalAxis(int axis, bool enabled)
{
    if (!isOpen() || (axis != 0 && axis != 1)) return false;
    std::lock_guard<std::mutex> lock(maskMutex_);
    if (!enabled && !ownedAxisMasks_[axis]) return true;  // 不是我们屏蔽的, 不越权解
    const std::string command = pna_protocol::lockAxisCommand(axis, enabled);
    if (command.empty()) return false;
    if (send(command))
    {
        ownedAxisMasks_[axis] = enabled;
        return true;
    }
    // 写失败时执行结果未知, 按【已屏蔽】记账, 让析构时再试一次解除。
    if (enabled) ownedAxisMasks_[axis] = true;
    return false;
}

bool PnaDriver::maskPhysicalButton(int button, bool enabled)
{
    if (!isOpen() || button < 1 || button > 5) return false;
    std::lock_guard<std::mutex> lock(maskMutex_);
    if (!enabled && !ownedButtonMasks_[button]) return true;
    const std::string command = pna_protocol::lockMouseButtonCommand(button, enabled);
    if (command.empty()) return false;
    if (send(command))
    {
        ownedButtonMasks_[button] = enabled;
        return true;
    }
    if (enabled) ownedButtonMasks_[button] = true;
    return false;
}

// 四个移动键 A/D/S/W。自动急停冻结的就是它们。
namespace
{
constexpr int kMovementKeys[4] = { 4, 7, 22, 26 };
}

bool PnaDriver::maskPhysicalKey(int hid, bool enabled)
{
    if (!isOpen() || !pna_protocol::isValidKeyCode(hid)) return false;
    std::lock_guard<std::mutex> lock(maskMutex_);
    if (!enabled && !ownedKeyMasks_[hid]) return true;
    for (size_t i = 0; i < movementKeysMasked_.size(); ++i) {
        if (kMovementKeys[i] == hid && movementKeysMasked_[i] && !movementMaskUncertain_) {
            ownedKeyMasks_[hid] = enabled;
            return true;
        }
    }
    const std::string command = pna_protocol::disableKeyCommand(hid, enabled);
    if (command.empty()) return false;
    if (send(command))
    {
        ownedKeyMasks_[hid] = enabled;
        return true;
    }
    if (enabled) ownedKeyMasks_[hid] = true;
    return false;
}

// 前提: 已持有 maskMutex_。
bool PnaDriver::enableMovementKeysLocked()
{
    bool okay = true;
    for (size_t i = 0; i < 4; ++i)
    {
        const int key = kMovementKeys[i];
        if (movementKeysMasked_[i]) continue;
        if (ownedKeyMasks_[key] || send(pna_protocol::disableKeyCommand(key, true)))
        {
            movementKeysMasked_[i] = true;
        }
        else
        {
            // 写失败不等于设备没收到屏蔽命令: 按已屏蔽记账并标记不确定, 交给收尾
            // 流程统一解除 —— 留一个"永远按不出来的移动键"比多解一次严重得多。
            movementKeysMasked_[i] = true;
            movementMaskUncertain_ = true;
            okay = false;
        }
    }
    return okay;
}

// 前提: 已持有 maskMutex_。
bool PnaDriver::releaseMovementKeysLocked()
{
    bool okay = true;
    for (size_t i = 0; i < 4; ++i)
    {
        const int key = kMovementKeys[i];
        if (!movementKeysMasked_[i]) continue;
        if (ownedKeyMasks_[key] || send(pna_protocol::disableKeyCommand(key, false)))
        {
            movementKeysMasked_[i] = false;
        }
        else
        {
            movementMaskUncertain_ = true;
            okay = false;
        }
    }
    return okay;
}

bool PnaDriver::maskRealKeyboard(int durationMs)
{
    // 自动急停的核心动作: 把玩家按住的方向键的【物理】输入冻住, 让角色凭游戏
    // 自身的停止行为滑停, 而不是注入反向键去"刹车"。这里只发屏蔽, 不注入任何键。
    if (!isOpen()) return false;
    std::lock_guard<std::mutex> lock(maskMutex_);

    if (durationMs > 0)
    {
        // 上一轮有不确定的屏蔽时, 先确认解除干净再重新开始。
        if (movementMaskUncertain_ && !releaseMovementKeysLocked()) return false;
        if (enableMovementKeysLocked()) return true;
        // 起不来就回到"全部解除", 不留半开的屏蔽状态。
        releaseMovementKeysLocked();
        return false;
    }

    const bool okay = releaseMovementKeysLocked();
    if (okay) movementMaskUncertain_ = false;
    return okay;
}

// ── 物理输入回读 ──────────────────────────────────────────────────────────
int PnaDriver::physicalButtonPressed(int button) const
{
    const int mask = buttons_.load();
    // -1 = 还没有一次有效读数。返回"未知"而不是乐观地当"没按下"。
    if (mask < 0 || button < 1 || button > 5) return -1;
    return (mask >> (button - 1)) & 1;
}

int PnaDriver::physicalKeyPressed(int hid) const
{
    if (!keysReady_.load()) return -1;         // 一次快照都没拿到
    if (keysRollover_.load()) return -1;       // 投影残缺, 不能断言"这个键没按下"
    if (hid >= pna_protocol::kModifierBase &&
        hid < pna_protocol::kModifierBase + pna_protocol::kModifierCount)
        return (keyMods_.load() >> (hid - pna_protocol::kModifierBase)) & 1;
    if (!pna_protocol::isValidKeyCode(hid)) return -1;
    return physicalKeys_[hid].load() ? 1 : 0;
}

// ── 轮询线程 ──────────────────────────────────────────────────────────────
void PnaDriver::refreshSafeRelease(std::chrono::steady_clock::time_point now)
{
    if (now - lastReleaseRefresh_ < std::chrono::milliseconds(kReleaseRefreshMs)) return;
    lastReleaseRefresh_ = now;
    // 每次调用都会重置设备侧的计时器; 只要程序还活着, 这道保护就不会触发。
    send(pna_protocol::releaseCommand(kReleaseWindowMs));
}

void PnaDriver::pollLoop()
{
    // P&A PRO 是单 HID 桥接盒子：插纯鼠标时 .keys() 必然回 ERR input_unavailable，
    // 插纯键盘时 .btns() 必然回 ERR input_unavailable。对不可用通道自动退避到 5 秒
    // 探测一次（兼顾热拔插换外设），避免高频刷错、抢占串口锁和刷爆日志。
    constexpr auto kUnavailableBackoff = std::chrono::seconds(5);
    bool btnsUnavailable = false;
    bool keysUnavailable = false;
    auto nextBtnsProbe = std::chrono::steady_clock::time_point::min();
    auto nextKeysProbe = std::chrono::steady_clock::time_point::min();
    auto isInputUnavailable = [](const std::string& resp) {
        return resp.find("input_unavailable") != std::string::npos;
    };

    int tick = 0;
    while (!stop_.load())
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(kPollIntervalMs));
        if (stop_.load()) break;
        if (!isOpen()) break;

        const auto now = std::chrono::steady_clock::now();
        std::string response;

        // 物理鼠标按键: 正常每轮都查；纯键盘盒子回 input_unavailable 后降频至 5 秒探一次。
        if (!btnsUnavailable || now >= nextBtnsProbe)
        {
            if (query(pna_protocol::buttonsQueryCommand(), response, kButtonsQueryTimeoutMs))
            {
                int mask = 0;
                if (pna_protocol::parseBareInt(response, mask))
                {
                    buttons_.store(mask & 0x1F);
                    if (btnsUnavailable)
                    {
                        btnsUnavailable = false;
                        std::cerr << "[PNA] 鼠标按键快照(.btns())已恢复" << std::endl;
                    }
                }
                else if (isInputUnavailable(response))
                {
                    buttons_.store(-1);
                    if (!btnsUnavailable)
                    {
                        btnsUnavailable = true;
                        std::cerr << "[PNA] 当前外设无鼠标按键快照(.btns() -> input_unavailable)，已自动暂停高频轮询" << std::endl;
                    }
                    nextBtnsProbe = now + kUnavailableBackoff;
                }
                else if (pna_protocol::isErrorResponse(response))
                {
                    noteRuntimeFailure(response);
                }
            }
        }

        // 物理键盘快照: 正常每 4 轮查一次；纯鼠标盒子回 input_unavailable 后降频至 5 秒探一次。
        if (++tick % kKeysPollEvery == 0 && (!keysUnavailable || now >= nextKeysProbe))
        {
            if (query(pna_protocol::keysQueryCommand(), response, kKeysQueryTimeoutMs))
            {
                pna_protocol::KeySnapshot snapshot;
                if (pna_protocol::parseKeySnapshot(response, snapshot))
                {
                    bool physical[256] = {};
                    int mods = 0;
                    bool usable = false;
                    pna_protocol::applyKeySnapshot(snapshot, physical, mods, usable);
                    for (int k = 0; k < 256; ++k) physicalKeys_[k].store(physical[k]);
                    keyMods_.store(mods);
                    keysRollover_.store(!usable);
                    keysReady_.store(true);
                    if (keysUnavailable)
                    {
                        keysUnavailable = false;
                        std::cerr << "[PNA] 键盘快照(.keys())已恢复" << std::endl;
                    }
                }
                else if (isInputUnavailable(response))
                {
                    keysReady_.store(false);
                    if (!keysUnavailable)
                    {
                        keysUnavailable = true;
                        std::cerr << "[PNA] 当前外设无键盘快照(.keys() -> input_unavailable)，已自动暂停高频轮询" << std::endl;
                    }
                    nextKeysProbe = now + kUnavailableBackoff;
                }
                else if (pna_protocol::isErrorResponse(response))
                {
                    keysReady_.store(false);
                    noteRuntimeFailure(response);
                }
            }
        }

        refreshSafeRelease(now);
    }
}

} // namespace mouse_driver
