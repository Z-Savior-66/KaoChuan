#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace license {

// Startup authorization stays mandatory; this policy applies only after login.
class HeartbeatPolicy {
public:
    static constexpr int intervalMs = 30 * 60 * 1000;
    static constexpr unsigned failureLimit = 3;
    static constexpr int recommendedSessionTtlSeconds = intervalMs / 1000 * (failureLimit + 1);

    // Move the first background check earlier, then keep the three-hour cadence.
    // Clients launched together no longer keep hitting the server together.
    static constexpr int firstDelayMs(std::uint32_t entropy) {
        return intervalMs - static_cast<int>(entropy % 30001u);
    }

    static constexpr int startupRetryDelayMs(std::uint32_t entropy) {
        return 1500 + static_cast<int>(entropy % 3001u);
    }

    // One complete session/model check is one result. True requests disconnect.
    constexpr bool recordResult(bool authorized) {
        if (authorized) {
            failures_ = 0;
            return false;
        }
        if (failures_ < failureLimit) ++failures_;
        return failures_ == failureLimit;
    }

    constexpr unsigned consecutiveFailures() const { return failures_; }

private:
    unsigned failures_ = 0;
};

inline bool IsAuthoritativeRevocationError(std::string_view error) {
    return error == "http_401" || error == "http_403" || error == "http_426" ||
        error == "session_rejected" || error == "response_signature_invalid" ||
        error == "response_nonce_mismatch" || error == "runtime_token_invalid" ||
        error == "integrity_failed" || error == "license_not_loaded" ||
        error == "runtime_gate_failed";
}

inline bool IsTransientAuthorizationError(std::string_view error) {
    return error == "dns_failed" || error == "connect_failed" ||
        error == "tls_send_failed" || error == "tls_handshake_eof" ||
        error == "bad_http_response" || error == "send_failed" ||
        error == "http_408" || error == "http_429" || error == "http_500" ||
        error == "http_502" || error == "http_503" || error == "http_504";
}

// Only startup gets one extra attempt. Runtime failures use the next scheduled
// round instead of multiplying requests while the server is already busy.
template<class Check, class Wait>
bool CheckStartupAuthorization(Check check, Wait wait, std::uint32_t entropy, std::string* error) {
    if (check(error)) return true;
    if (!IsTransientAuthorizationError(*error)) return false;
    wait(HeartbeatPolicy::startupRetryDelayMs(entropy));
    return check(error);
}

} // namespace license
