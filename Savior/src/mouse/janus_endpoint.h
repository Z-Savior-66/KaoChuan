#pragma once
#include <string>
#include <string_view>

namespace mouse_driver {
// Missing/invalid selection migrates the old IP-or-serial rule once on load.
inline std::string janusTransport(std::string_view selected, std::string_view legacyIp) {
    if (selected == "serial" || selected == "udp") return std::string(selected);
    return legacyIp.empty() ? "serial" : "udp";
}
}
