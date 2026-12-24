#pragma once

#include "janus_connection.h"
#include <array>
#include <functional>
#include <stop_token>

namespace janus {

// Selectable end-to-end rates. This device/driver combination was verified at
// 10M; historical higher rates remain read-only recovery probes in the opener.
inline constexpr std::array<unsigned, 10> kSerialBaudPresets{
    115200, 921600, 1000000, 1500000, 2000000, 3000000, 4000000,
    6000000, 7500000, 10000000
};
inline constexpr bool isSerialTargetBaudSupported(unsigned baud)
{
    return baud >= 115200 && baud <= 10000000 &&
        (baud <= 1000000 || 15000000u % baud == 0 ||
         12000000u % baud == 0 || 10000000u % baud == 0);
}

struct SerialConnectOptions {
    int probeTimeoutMs = 150;
    int switchTimeoutMs = 250;
    int trialTimeoutMs = 3000;
    bool keepVerifiedFallback = false;
};

struct SerialConnectResult {
    std::unique_ptr<JanusConnection> connection;
    std::unique_ptr<JanusConnection> fallback;
    unsigned detectedBaud = 0;
    unsigned recoveredBaud = 0; // Failed target, but the old rate answered after recovery.
};

using SerialTransportOpener = std::function<TransportPtr(
    const std::string&, unsigned, std::string&)>;

struct SerialDiscoveryResult {
    std::unique_ptr<JanusConnection> connection;
    std::string port;
    unsigned baud = 0;
};
// Read-only discovery: never switches baud, saves configuration or injects input.
SerialDiscoveryResult discoverSerial(const std::vector<std::string>& ports,
    std::stop_token stop = {}, int timeoutMs = 70,
    const SerialTransportOpener& opener = makeSerialTransport);

// Only queries versions while probing. A returned connection has answered at
// targetBaud; no input, push subscription or Flash save is sent here.
SerialConnectResult openSerialAuto(const std::string& port, unsigned targetBaud,
    std::string& error, const SerialConnectOptions& options = {},
    const SerialTransportOpener& opener = makeSerialTransport);

} // namespace janus
