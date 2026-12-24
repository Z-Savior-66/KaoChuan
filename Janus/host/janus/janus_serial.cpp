#include "janus_serial.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

namespace janus {

SerialDiscoveryResult discoverSerial(const std::vector<std::string>& ports,
    std::stop_token stop,int timeoutMs,const SerialTransportOpener& opener)
{
    for(const auto& port:ports) {
        for(unsigned baud:{6000000u,10000000u,7500000u,4000000u,3000000u,2000000u,
            1500000u,1000000u,921600u,115200u,230400u,460800u,500000u,12000000u,8000000u,12500000u}) {
            if(stop.stop_requested())return {};
            std::string error;auto transport=opener(port,baud,error);
            if(!transport || !transport->ok())continue;
            auto connection=std::make_unique<JanusConnection>(std::move(transport));VersionInfo version;
            if(connection->queryVersion(version,std::clamp(timeoutMs,1,200)) ||
                (!stop.stop_requested() && connection->queryVersion(version,std::clamp(timeoutMs,1,200))))
                return {std::move(connection),port,baud};
        }
    }
    return {};
}

SerialConnectResult openSerialAuto(const std::string& port, unsigned targetBaud,
    std::string& error, const SerialConnectOptions& options,
    const SerialTransportOpener& opener)
{
    error.clear();
    SerialConnectResult result;
    if (targetBaud < 115200 || targetBaud > 10000000) {
        error = "Janus 目标波特率必须在 115200～10000000 之间。";
        return result;
    }
    if (!isSerialTargetBaudSupported(targetBaud)) {
        error = "Janus 的 CH346 串口不支持目标波特率 " + std::to_string(targetBaud) +
            "。请选择 6000000 或 10000000；12.5M 是 MCU 上限，并非整条串口链路的可用档位。本次未切换盒子速率。";
        return result;
    }
    std::vector<unsigned> candidates;
    auto add = [&](unsigned baud) {
        if (std::find(candidates.begin(), candidates.end(), baud) == candidates.end())
            candidates.push_back(baud);
    };
    add(targetBaud);
    add(6000000); // Factory default, also the common recovery rate.
    add(10000000); // Check the common high-speed rate before the lower presets.
    for (const auto baud : kSerialBaudPresets) add(baud);
    // Historical values remain read-only probes for recovery, never targets.
    for (const auto baud : {230400u, 460800u, 500000u, 8000000u, 12000000u, 12500000u}) add(baud);

    const int probeTimeout = std::max(1, options.probeTimeoutMs);
    const int switchTimeout = std::max(1, options.switchTimeoutMs);
    std::string openError;
    auto open = [&](unsigned baud) -> std::unique_ptr<JanusConnection> {
        std::string failure;
        auto transport = opener(port, baud, failure);
        if (!transport || !transport->ok()) {
            openError = failure;
            return nullptr;
        }
        return std::make_unique<JanusConnection>(std::move(transport));
    };
    VersionInfo version;
    std::unique_ptr<JanusConnection> conn;
    std::string targetOpenError;
    const auto keepFallback = [&] {
        if (!options.keepVerifiedFallback || !conn) return;
        result.recoveredBaud = result.detectedBaud;
        result.fallback = std::move(conn);
    };
    for (const auto baud : candidates) {
        conn = open(baud);
        if (!conn && baud == targetBaud) {
            // Do not switch a reachable board to a rate the PC cannot open.
            targetOpenError = "Janus 无法打开串口的目标波特率 " + std::to_string(targetBaud) +
                "：" + (openError.empty() ? port : openError);
            if (!options.keepVerifiedFallback) { error = targetOpenError; return result; }
        }
        // A second query lets a partial frame at the previous rate drain out.
        if (conn && (conn->queryVersion(version, probeTimeout) ||
                     conn->queryVersion(version, probeTimeout))) {
            result.detectedBaud = baud;
            break;
        }
        conn.reset(); // Release the COM handle before testing the next rate.
    }
    if (!conn) {
        error = targetOpenError.empty() ? port + " 已打开，但所有探测档位均无 Janus 版本回复。请核对控制口、盒子供电与固件；另一控制串口占用时可先关闭。" : targetOpenError;
        return result;
    }
    if (!targetOpenError.empty()) {
        error = targetOpenError;
        keepFallback();
        return result;
    }
    if (result.detectedBaud == targetBaud) {
        if (version.fwVer >= 0x0119) {
            // A previous process may have exited during an unconfirmed trial.
            // Adopt this already-verified rate without changing the UART clock.
            std::vector<uint8_t> current; putU32(current, targetBaud);
            Frame ack;
            if (!conn->request(kCmdSetBaud, true, current, kRespAck, ack, switchTimeout) ||
                ack.cmd != kRespAck || !conn->queryVersion(version, switchTimeout)) {
                error = "Janus 已匹配当前速率，但未能确认接管连接，请重新连接。";
                return result;
            }
        }
        result.connection = std::move(conn);
        return result;
    }

    std::vector<uint8_t> payload{
        static_cast<uint8_t>(targetBaud), static_cast<uint8_t>(targetBaud >> 8),
        static_cast<uint8_t>(targetBaud >> 16), static_cast<uint8_t>(targetBaud >> 24)
    };
    // API 5 adds an optional trial lease to SET_BAUD. Older firmware retains
    // its original 4-byte command, so existing devices remain compatible.
    bool guarded = false;
    const auto trialMs = static_cast<uint16_t>(std::clamp(options.trialTimeoutMs, 1000, 10000));
    uint16_t token = 0;
    if (version.fwVer >= 0x0119) {
        Frame apiReply; ApiInfo api;
        if (!conn->request(kCmdGetApiVersion, true, {}, kRespApiVersion, apiReply, switchTimeout) ||
            !parseApiVersion(apiReply, api) || api.api < 5) {
            error = "Janus 无法确认波特率回退能力，本次没有切换速率。";
            keepFallback();
            return result;
        }
        guarded = true;
        static std::atomic<unsigned> tokens{1};
        do { token = static_cast<uint16_t>(tokens.fetch_add(1, std::memory_order_relaxed)); } while (!token);
        putU16(payload, trialMs); putU16(payload, token);
    }
    const auto issuedAt = std::chrono::steady_clock::now();
    Frame reply;
    const bool replied = conn->request(kCmdSetBaud, true, payload, kRespAck, reply, switchTimeout);
    if (replied && reply.cmd == kRespNak) {
        error = "Janus 已匹配 " + std::to_string(result.detectedBaud) +
            "，但盒子拒绝切换到 " + std::to_string(targetBaud) + "。";
        if (reply.payload.size() > 1 && reply.payload[1] == kNakBusy)
            error += "请等待上一次切速自动回退后重试。";
        else if (options.keepVerifiedFallback && conn->queryVersion(version,switchTimeout)) keepFallback();
        return result;
    }

    // Keep the Windows COM handle open through the switch. Reopening it can
    // reset the USB bridge while the board is waiting for target-rate data.
    const auto setHostRate = [&](unsigned baud, std::string& failure) {
        if (conn) {
            const auto changed = conn->changeSerialBaud(baud, failure);
            if (changed == SerialBaudChange::Changed) return true;
            conn.reset();
            if (changed == SerialBaudChange::Failed) return false;
        }
        conn = open(baud);
        if (!conn) failure = openError;
        return static_cast<bool>(conn);
    };
    std::string switchError;
    bool targetVerified = false;
    if (setHostRate(targetBaud, switchError)) {
        for (int attempt = 0; attempt < 3 && !targetVerified; ++attempt)
            targetVerified = conn->queryVersion(version, switchTimeout);
        if (targetVerified) {
            bool confirmed = !guarded;
            if (guarded) {
                auto confirmation = payload;
                confirmation[4] = confirmation[5] = 0;
                for (int retry = 0; retry < 2; ++retry) {
                    Frame ack;
                    if (conn->request(kCmdSetBaud, true, confirmation, kRespAck, ack, switchTimeout)) {
                        confirmed = ack.cmd == kRespAck;
                        break;
                    }
                }
            }
            if (confirmed && (conn->queryVersion(version, switchTimeout) ||
                              conn->queryVersion(version, switchTimeout))) {
                result.connection = std::move(conn);
                return result;
            }
            switchError = confirmed ? "目标速率已确认，但复核时盒子没有回复。"
                                    : "目标速率收到版本回复，但盒子未确认切速请求。";
        }
    }
    if (switchError.empty()) switchError = "控制口已设为目标速率，但盒子没有有效版本回复。";
    if (guarded) {
        // The firmware can wait up to 250 ms to drain the old-rate reply
        // before it starts the trial. Don't mistake that window for rollback.
        const auto earliest = issuedAt + std::chrono::milliseconds(250 + trialMs);
        const auto deadline = earliest + std::chrono::milliseconds(500);
        std::string recoveryError;
        if (setHostRate(result.detectedBaud, recoveryError)) {
            std::this_thread::sleep_until(earliest);
            while (std::chrono::steady_clock::now() < deadline) {
                if (conn->queryVersion(version, probeTimeout)) {
                    result.recoveredBaud = result.detectedBaud;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
        error = "Janus 切换到 " + std::to_string(targetBaud) + " 失败。" + switchError;
        error += result.recoveredBaud
            ? "盒子已恢复 " + std::to_string(result.recoveredBaud) + " 并收到有效回复。"
            : "未能确认自动恢复，请断电重上电后以原速率重新连接。";
        if (result.recoveredBaud) keepFallback();
        return result;
    }
    error = "Janus 已匹配 " + std::to_string(result.detectedBaud) +
        "，但切换到 " + std::to_string(targetBaud) + " 失败。" + switchError +
        "请重新连接；另一串口同时使用时须设为相同波特率。";
    return result;
}

} // namespace janus
