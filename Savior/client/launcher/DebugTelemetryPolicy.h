#pragma once
#include <string_view>
#include <initializer_list>

namespace launcher_security {
// Inheritance flags, timing and a generic hypervisor bit describe the host environment
// (e.g. Win11 VBS/HVCI/WSL2); none alone establishes an attached debugger or real VM.
inline const char* telemetryEvent(std::string_view bits) {
    if (bits.find("\"vmp\":\"crc\"") != std::string_view::npos ||
        bits.find("\"vmp_crc\":\"fail\"") != std::string_view::npos) {
        return "integrity_fail";
    }
    for (auto key : {"\"dbg\":", "\"remote\":", "\"debugport\":", "\"dbgobj\":",
                     "\"kdbg\":", "\"vmp\":\"debugger\"", "\"vmp_dbg\":\"1\""}) {
        if (bits.find(key) != std::string_view::npos) return "debug_detected";
    }
    if (bits.find("\"vm_real\":") != std::string_view::npos) {
        return "vm_detected";
    }
    return nullptr;
}

inline int telemetrySeverity(std::string_view bits) {
    const char* ev = telemetryEvent(bits);
    if (!ev) return 0;
    if (std::string_view(ev) == "vm_detected") return 1;
    return 3;
}
}
