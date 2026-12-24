/**
 * @file    janus_transport.cpp
 * @brief   Janus 平台传输实现（Winsock UDP / Win32 串口）
 *
 * ============================================================================
 * 为什么不用项目里现成的 SerialPort
 * ============================================================================
 * `Apotheosis/src/modules/makcu` 里那个 `SerialPort` 是**文本命令式**的封装：
 * 字符串命令 + 异步命令队列 + future 应答匹配。
 *
 * 而 Janus 需要的是：
 *   · 二进制帧（自己组帧、自己算 CRC）
 *   · **一个后台收线程持续读**（因为要收板子的主动推送）
 *   · 注入发送不等待协议应答，传输层不增加后台发送队列
 *   · 串口独立收发；发送调用仍可能等待 Windows 驱动完成写入
 *
 * 两者的模型对不上 —— 硬套反而要把现成的封装拆开。所以这里写一个小的，
 * 只实现 ITransport 的三个动作：send / recv / ok。
 *
 * ============================================================================
 * 平台无关性
 * ============================================================================
 * 真正的实现只在 `_WIN32` 下编译（Apotheosis 本身只跑 Windows）。
 * 其他平台编译成"返回不支持"的桩 —— 这样本文件在任何机器上都能编译，
 * 于是可以在 macOS 上做语法检查，而连接层的单元测试用假传输即可跑通。
 */

#include "janus_transport.h"

#if defined(_WIN32)
#define JANUS_PLATFORM_IO 1
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#define _WINSOCKAPI_
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <atomic>
#include <mutex>
#include <string>
#endif

namespace janus
{

#if defined(JANUS_PLATFORM_IO)

/* ==========================================================================
 * 公共：Winsock 生命周期
 * ========================================================================== */

namespace
{
    /**
     * WSAStartup 是进程级的，引用计数即可。
     * 用静态对象保证只初始化一次、退出时清理。
     */
    struct WinsockGuard
    {
        bool ok = false;
        WinsockGuard()
        {
            WSADATA d{};
            ok = (WSAStartup(MAKEWORD(2, 2), &d) == 0);
        }
        ~WinsockGuard()
        {
            if (ok) { WSACleanup(); }
        }
    };

    WinsockGuard& winsock()
    {
        static WinsockGuard g;
        return g;
    }
}

/* ==========================================================================
 * UDP（网口）
 * ========================================================================== */

class UdpTransport final : public ITransport
{
public:
    UdpTransport(SOCKET s, std::string label, uint16_t localPort, uint16_t dstPort)
        : sock_(s), label_(std::move(label))
    {
        (void)localPort;
        (void)dstPort;
    }

    ~UdpTransport() override
    {
        if (sock_ != INVALID_SOCKET)
        {
            closesocket(sock_);
            sock_ = INVALID_SOCKET;
        }
    }

    int send(const uint8_t* data, size_t len) override
    {
        if (sock_ == INVALID_SOCKET || data == nullptr || len == 0) { return 0; }
        const int n = ::send(sock_, reinterpret_cast<const char*>(data),
                             static_cast<int>(len), 0);
        if (n < 0)
        {
            setError("UDP 发送失败，WSA=" + std::to_string(WSAGetLastError()));
        }
        return n;
    }

    int recv(uint8_t* buf, size_t cap) override
    {
        if (sock_ == INVALID_SOCKET || buf == nullptr || cap == 0) { return -1; }
        const int n = ::recv(sock_, reinterpret_cast<char*>(buf),
                             static_cast<int>(cap), 0);
        if (n == SOCKET_ERROR)
        {
            const int e = WSAGetLastError();
            if (e == WSAETIMEDOUT || e == WSAEWOULDBLOCK) { return 0; }  /* 正常超时 */
            /* 连接被重置：Windows 会在收到 ICMP 端口不可达时这样报。
             * 不当作致命 —— UDP 无连接，下一次发可能就好了。 */
            if (e == WSAECONNRESET) { return 0; }
            setError("UDP 接收失败，WSA=" + std::to_string(e));
            return -1;
        }
        return n;
    }

    bool ok() const override { return sock_ != INVALID_SOCKET; }
    const char* name() const override { return label_.c_str(); }
    const std::string& lastError() const override
    {
        /* 收线程（recv）与调用线程（send）都可能在错误路径写 lastErr_，
         * 读侧（连接层构造/驱动 lastError()）可能同时读 → 必须互斥，
         * 否则并发写 std::string 会直接踩堆。
         *
         * ★ 残留窗口：接口返回的是**引用**，锁在返回时就释放了。
         *   所以调用方必须**立即拷贝**（现有两处调用方都是 `lastError_ = ...->lastError()`），
         *   不要在手里长期持有这个引用。改接口为按值返回要动 ITransport 与测试里的假传输，
         *   收益不抵改动面，故在此写明。 */
        std::lock_guard<std::mutex> lk(errMutex_);
        return lastErr_;
    }

    void setRecvTimeout(int waitMs) override
    {
        if (sock_ == INVALID_SOCKET) { return; }
        /* Windows 的 SO_RCVTIMEO 要的是**以毫秒为单位的 DWORD**（不是 timeval）。 */
        DWORD t = static_cast<DWORD>(waitMs > 0 ? waitMs : 1);
        if (setsockopt(sock_, SOL_SOCKET, SO_RCVTIMEO,
                       reinterpret_cast<const char*>(&t), sizeof(t)) == SOCKET_ERROR)
        {
            setError("设置接收超时失败，WSA=" + std::to_string(WSAGetLastError()));
        }
    }

private:
    void setError(std::string text)
    {
        std::lock_guard<std::mutex> lk(errMutex_);
        lastErr_ = std::move(text);
    }

    SOCKET      sock_ = INVALID_SOCKET;
    std::string label_;
    mutable std::mutex errMutex_;
    std::string lastErr_;
};

TransportPtr makeUdpTransport(const std::string& ip, uint16_t dstPort,
                              uint16_t sourcePort, std::string& err)
{
    if (!winsock().ok)
    {
        err = "Winsock 初始化失败";
        return nullptr;
    }

    /* 地址先解析（支持域名，虽然一般直接填 IP）
     * ★ 第三参是 PVOID —— 直接传 &dst.sin_addr（in_addr*）是对的，
     *   不要"改成" (sockaddr*) 或加了 sizeof 参数（那是 POSIX inet_pton 的写法）。 */
    sockaddr_in dst{};
    dst.sin_family = AF_INET;
    dst.sin_port   = htons(dstPort);
    if (InetPtonA(AF_INET, ip.c_str(), &dst.sin_addr) != 1)
    {
        err = "无效的板子 IP: " + ip;
        return nullptr;
    }

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET)
    {
        err = "创建 UDP socket 失败，WSA=" + std::to_string(WSAGetLastError());
        return nullptr;
    }

    /* ★ bind 到本机（源端口）。
     *   板子靠"最后跟它说话的人"回包，所以**必须固定源端口**，
     *   否则系统每次分配不同端口，板子会把推送发到旧的端口去。
     *   sourcePort=0 时系统分配一个，只要本 socket 一直活着就不会变。 */
    sockaddr_in local{};
    local.sin_family      = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port        = htons(sourcePort);
    if (bind(s, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR)
    {
        const int e = WSAGetLastError();
        closesocket(s);
        err = "bind 本地端口失败" +
              (sourcePort ? ("（端口 " + std::to_string(sourcePort) + " 可能被占用）") : "") +
              "，WSA=" + std::to_string(e);
        return nullptr;
    }

    /* ★ connect：UDP 也能 connect —— 作用只是"记住对端"。
     *   连上之后 send() 不用带地址，recv() 也只收板子的包。
     *   正好对应固件侧单 socket + 对端学习的设计。 */
    if (connect(s, reinterpret_cast<sockaddr*>(&dst), sizeof(dst)) == SOCKET_ERROR)
    {
        const int e = WSAGetLastError();
        closesocket(s);
        err = "connect 到板子失败，WSA=" + std::to_string(e);
        return nullptr;
    }

    /* 查回实际使用的本地端口，写进日志 —— 现场排查时这个很有用 */
    uint16_t usedPort = sourcePort;
    {
        sockaddr_in me{};
        /* ★ Windows 的 getsockname 第三参是 int*（POSIX 是 socklen_t*）
         *   这里刻意用 int，和 winsock2.h 的声明对齐。 */
        int ml = sizeof(me);
        if (getsockname(s, reinterpret_cast<sockaddr*>(&me), &ml) == 0)
        {
            usedPort = ntohs(me.sin_port);
        }
    }

    const std::string label = "udp " + ip + ":" + std::to_string(dstPort) +
                              " (本地 " + std::to_string(usedPort) + ")";
    err.clear();
    return TransportPtr(new UdpTransport(s, label, usedPort, dstPort));
}

/* ==========================================================================
 * 串口（CH346C 的 COM 口）
 * ========================================================================== */

static bool configureSerialTimeouts(HANDLE handle, int readMs, std::string& error)
{
    COMMTIMEOUTS timeouts{};
    // Read available bytes immediately, or wait for the first byte when idle.
    timeouts.ReadIntervalTimeout = MAXDWORD;
    timeouts.ReadTotalTimeoutMultiplier = MAXDWORD;
    timeouts.ReadTotalTimeoutConstant = static_cast<DWORD>(readMs > 0 ? readMs : 1);
    timeouts.WriteTotalTimeoutConstant = 1000;
    if (SetCommTimeouts(handle, &timeouts)) return true;
    const DWORD code = GetLastError();
    error = "设置串口收发超时失败（Win32 " + std::to_string(code) + "）。";
    return false;
}

class SerialTransport final : public ITransport
{
public:
    SerialTransport(HANDLE h, HANDLE rxEvent, HANDLE txEvent, std::string port, unsigned baud)
        : h_(h), rxEvent_(rxEvent), txEvent_(txEvent), port_(std::move(port)),
          label_(port_ + "@" + std::to_string(baud)) {}

    ~SerialTransport() override
    {
        if (h_ != INVALID_HANDLE_VALUE)
        {
            CloseHandle(h_);
            h_ = INVALID_HANDLE_VALUE;
        }
        if (rxEvent_) { CloseHandle(rxEvent_); }
        if (txEvent_) { CloseHandle(txEvent_); }
    }

    int send(const uint8_t* data, size_t len) override
    {
        if (!ok() || data == nullptr || len == 0) { return 0; }
        // Each direction owns an event. A pending read must never serialize
        // a small injection write behind the reader's timeout on this handle.
        OVERLAPPED operation{};
        operation.hEvent = txEvent_;
        ResetEvent(txEvent_);
        DWORD written = 0;
        if (!WriteFile(h_, data, static_cast<DWORD>(len), &written, &operation))
        {
            const DWORD error = GetLastError();
            if (error != ERROR_IO_PENDING || !GetOverlappedResult(h_, &operation, &written, TRUE))
            {
                const DWORD finalError = error == ERROR_IO_PENDING ? GetLastError() : error;
                setError("串口写失败，err=" + std::to_string(finalError));
                return -1;
            }
        }
        return static_cast<int>(written);
    }

    int recv(uint8_t* buf, size_t cap) override
    {
        if (!ok() || buf == nullptr || cap == 0) { return -1; }
        OVERLAPPED operation{};
        operation.hEvent = rxEvent_;
        ResetEvent(rxEvent_);
        DWORD got = 0;
        if (!ReadFile(h_, buf, static_cast<DWORD>(cap), &got, &operation))
        {
            DWORD e = GetLastError();
            if (e == ERROR_IO_PENDING)
            {
                if (GetOverlappedResult(h_, &operation, &got, TRUE)) { return static_cast<int>(got); }
                e = GetLastError();
            }
            /* 超时是正常情况（COMMTIMEOUTS 就是这么配的） */
            if (e == ERROR_TIMEOUT || e == ERROR_OPERATION_ABORTED) { return 0; }
            setError("串口读失败，err=" + std::to_string(e));
            return -1;
        }
        return static_cast<int>(got);
    }

    bool ok() const override { return h_ != INVALID_HANDLE_VALUE; }
    const char* name() const override { return label_.c_str(); }
    const std::string& lastError() const override
    {
        /* 见 UdpTransport::lastError()：send（调用线程）与 recv（收线程）
         * 都会在错误路径写 lastErr_，读写必须互斥；返回的引用要立即拷贝。 */
        std::lock_guard<std::mutex> lk(errMutex_);
        return lastErr_;
    }

    void setRecvTimeout(int waitMs) override
    {
        if (!ok()) { return; }
        std::string error;
        if (!configureSerialTimeouts(h_, waitMs, error)) setError(std::move(error));
    }

    SerialBaudChange changeSerialBaud(unsigned baud, std::string& err) override
    {
        DCB dcb{};
        dcb.DCBlength = sizeof(dcb);
        if (!GetCommState(h_, &dcb)) {
            const DWORD code = GetLastError();
            err = "读取 " + port_ + " 串口配置失败（Win32 " + std::to_string(code) + "）";
            return SerialBaudChange::Failed;
        }
        dcb.BaudRate = static_cast<DWORD>(baud);
        if (!SetCommState(h_, &dcb)) {
            const DWORD code = GetLastError();
            err = port_ + " 无法应用 " + std::to_string(baud) +
                " 波特率（Win32 " + std::to_string(code) + "）";
            return SerialBaudChange::Failed;
        }
        // Old-speed RX bytes cannot be fed to the new-speed parser.
        PurgeComm(h_, PURGE_RXCLEAR);
        label_ = port_ + "@" + std::to_string(baud);
        return SerialBaudChange::Changed;
    }

private:
    void setError(std::string text)
    {
        std::lock_guard<std::mutex> lk(errMutex_);
        lastErr_ = std::move(text);
    }

    HANDLE      h_ = INVALID_HANDLE_VALUE;
    HANDLE      rxEvent_ = nullptr;
    HANDLE      txEvent_ = nullptr;
    std::string port_;
    std::string label_;
    mutable std::mutex errMutex_;
    std::string lastErr_;
};

TransportPtr makeSerialTransport(const std::string& portName, unsigned baud,
                                 std::string& err)
{
    if (portName.empty()) {
        err = "未选择 Janus 控制串口。";
        return nullptr;
    }
    /* COM10 及以上必须用 \\.\ 前缀 */
    std::string path = portName;
    if (path.rfind("\\\\.\\", 0) != 0)
    {
        path = "\\\\.\\" + path;
    }

    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                           0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE)
    {
        const DWORD code = GetLastError();
        err = "打开 " + portName + " 失败（Win32 " + std::to_string(code) + "）。";
        if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND || code == ERROR_DEVICE_NOT_CONNECTED)
            err += "Windows 未找到该串口，请在设备管理器核对端口和 CH346 驱动。";
        else if (code == ERROR_ACCESS_DENIED || code == ERROR_SHARING_VIOLATION)
            err += "串口可能被占用，请关闭其他连接或串口工具。";
        return nullptr;
    }

    DCB dcb{};
    dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(h, &dcb))
    {
        const DWORD code = GetLastError();
        err = "读取 " + portName + " 串口配置失败（Win32 " + std::to_string(code) + "）";
        CloseHandle(h);
        return nullptr;
    }

    /* 8N1，无流控。
     *
     * ★ 为什么 PC 侧不开 RTS/CTS：
     *   固件确实开了 RTS/CTS，但那是 **MCU ↔ CH346C 的 UART 之间**。
     *   PC 到 CH346C 走的是 USB，流控由芯片和驱动内部处理，
     *   PC 侧的 COM 流控开关管不到那一段。这里设 none 是正确且最兼容的。 */
    dcb.BaudRate = static_cast<DWORD>(baud);
    dcb.ByteSize = 8;
    dcb.Parity   = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary  = TRUE;
    dcb.fParity  = FALSE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDsrSensitivity = FALSE;
    dcb.fDtrControl  = DTR_CONTROL_ENABLE;
    dcb.fRtsControl  = RTS_CONTROL_ENABLE;   /* 保持 RTS 有效，某些桥芯片需要 */
    dcb.fOutX = FALSE;
    dcb.fInX  = FALSE;
    dcb.fErrorChar = FALSE;
    dcb.fNull = FALSE;
    dcb.fAbortOnError = FALSE;

    if (!SetCommState(h, &dcb))
    {
        const DWORD code = GetLastError();
        err = portName + " 的 Windows 串口驱动拒绝 " + std::to_string(baud) +
            " 波特率（Win32 " + std::to_string(code) + "）。请核对 CH346 的 WCH VCP 驱动。";
        CloseHandle(h);
        return nullptr;
    }

    /* 缓冲开大一点：高速率（6Mbps）下收线程偶尔被调度延迟，
     * 驱动侧缓冲能吸收这段时间的数据，不至于丢。 */
    SetupComm(h, 8192, 8192);
    PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR | PURGE_RXABORT | PURGE_TXABORT);
    if (!configureSerialTimeouts(h, 1, err)) {
        CloseHandle(h);
        return nullptr;
    }

    HANDLE rxEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE txEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!rxEvent || !txEvent)
    {
        const DWORD error = GetLastError();
        if (rxEvent) { CloseHandle(rxEvent); }
        if (txEvent) { CloseHandle(txEvent); }
        CloseHandle(h);
        err = "创建串口收发事件失败，err=" + std::to_string(error);
        return nullptr;
    }

    err.clear();
    return TransportPtr(new SerialTransport(h, rxEvent, txEvent, portName, baud));
}

/* ==========================================================================
 * 非 Windows 平台：桩
 * ========================================================================== */

#else   /* !JANUS_PLATFORM_IO */

TransportPtr makeUdpTransport(const std::string&, uint16_t, uint16_t, std::string& err)
{
    err = "Janus 的 UDP 传输只在 Windows 上实现（Apotheosis 本身也只跑 Windows）";
    return nullptr;
}

TransportPtr makeSerialTransport(const std::string&, unsigned, std::string& err)
{
    err = "Janus 的串口传输只在 Windows 上实现（Apotheosis 本身也只跑 Windows）";
    return nullptr;
}

#endif  /* JANUS_PLATFORM_IO */

} // namespace janus
