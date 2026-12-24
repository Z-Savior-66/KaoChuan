/**
 * @file    janus_transport.h
 * @brief   Janus 传输抽象层
 *
 * ★ 为什么要抽象
 *   连接层的状态机（对端学习、异步上报缓存、ACK 匹配、断连判定）是**逻辑**，
 *   和"用 UDP 还是串口"无关。把平台 I/O 藏在 ITransport 后面之后，
 *   这套状态机就能在**任何机器上**用假传输做单元测试 —— 不需要板子。
 *
 *   真实实现分两个：
 *     · UDP（网口）—— Winsock
 *     · 串口       —— Windows COM
 *   两者都只在 janus_transport.cpp 里，连接层一行都看不到平台 API。
 *
 * 设计取舍：UDP 用 **connected socket**（bind 本地 + connect 对端）。
 *   这样 send() 不用带地址，recv() 也只会收到板子的包，
 *   正好对应固件侧"单 socket + 对端学习"的设计。
 */

#pragma once

#include <cstdint>
#include <cstddef>
#include <memory>
#include <string>

namespace janus
{

enum class SerialBaudChange { Unsupported, Failed, Changed };

class ITransport
{
public:
    virtual ~ITransport() = default;

    /** 直接发送，不等待协议应答。串口可能等待驱动写完成；不增加软件发送队列。
     *  返回实际发出的字节数；< 0 表示失败。每个连接须串行调用 send。 */
    virtual int send(const uint8_t* data, size_t len) = 0;

    /** 接收，等待上限由 setRecvTimeout 设置；同一连接只允许一个接收者。
     *  返回读到的字节数；0 = 暂时没有数据；< 0 表示链路出错。 */
    virtual int recv(uint8_t* buf, size_t cap) = 0;

    /** 链路当前是否可用（UDP 恒为 true；串口看句柄） */
    virtual bool ok() const = 0;

    /** 用于日志/诊断的名字，例如 "udp 192.168.7.2:17890" 或 "COM4@6000000" */
    virtual const char* name() const = 0;

    /** 上一次错误描述 */
    virtual const std::string& lastError() const = 0;

    /** 让 recv 最多阻塞 waitMs 毫秒（默认非阻塞）。
     *  连接层的收线程用它做节流，避免 100% 空转占一个核。 */
    virtual void setRecvTimeout(int waitMs) = 0;

    // Call only on an unpublished connection with no read or write in flight.
    virtual SerialBaudChange changeSerialBaud(unsigned, std::string&)
    { return SerialBaudChange::Unsupported; }
};

using TransportPtr = std::unique_ptr<ITransport>;

/**
 * @brief 建一个 UDP 传输
 * @param ip          板子 IP（例如 "192.168.7.2"）
 * @param dstPort     板子端口（固件默认 17890）
 * @param sourcePort  本机源端口；0 = 让系统分配（推荐，避免和别的进程撞）
 * @param err         失败时写入原因
 * @return 非空表示成功
 *
 * @note 用 connected socket：connect 之后 send() 不带地址，recv() 只收板子的包。
 */
TransportPtr makeUdpTransport(const std::string& ip, uint16_t dstPort,
                              uint16_t sourcePort, std::string& err);

/**
 * @brief 建一个串口传输
 * @param portName 例如 "COM7"
 * @param baud     波特率（**必须与固件一致**；CH346 双串口还有"两路同值"的约束）
 * @param err      失败时写入原因
 */
TransportPtr makeSerialTransport(const std::string& portName, unsigned baud,
                                 std::string& err);

} // namespace janus
