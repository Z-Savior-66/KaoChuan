#pragma once
#include <windows.h>
#include <array>
#include <charconv>
#include <string>
#include <string_view>

namespace ndi {
// The helper's public receiver settings supply the unicast discovery target.
// Do not read DPAPI credentials or modify the global NDI configuration.
inline std::wstring receiverSetting(const wchar_t* name) {
    std::array<wchar_t, 64> value{};
    DWORD bytes = DWORD(sizeof(value));
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Apotheosis\\NdiSender", name,
                    RRF_RT_REG_SZ, nullptr, value.data(), &bytes) != ERROR_SUCCESS)
        return {};
    return value.data();
}
inline bool validDiscoveryPeer(std::string_view address) {
    std::array<unsigned, 4> parts{};
    size_t start = 0;
    for (size_t i = 0; i < parts.size(); ++i) {
        const size_t end = address.find('.', start);
        const size_t length = (end == std::string_view::npos ? address.size() : end) - start;
        if (!length || length > 3 || (length > 1 && address[start] == '0')) return false;
        const auto parsed = std::from_chars(address.data() + start, address.data() + start + length, parts[i]);
        if (parsed.ec != std::errc{} || parsed.ptr != address.data() + start + length || parts[i] > 255)
            return false;
        if (i == 3) {
            if (end != std::string_view::npos) return false;
        } else {
            if (end == std::string_view::npos) return false;
            start = end + 1;
        }
    }
    return parts[0] != 0 && parts[0] != 127 && parts[0] < 224;
}
inline std::string configuredDiscoveryPeer() {
    if (receiverSetting(L"Role") != L"Receiver" || receiverSetting(L"AppliedRole") != L"Receiver")
        return {};
    const auto peer = receiverSetting(L"Peer");
    if (peer.empty() || peer != receiverSetting(L"AppliedPeer")) return {};
    std::string result;
    for (const wchar_t c : peer) {
        if (c > 127) return {};
        result.push_back(char(c));
    }
    return validDiscoveryPeer(result) ? result : std::string{};
}
}
