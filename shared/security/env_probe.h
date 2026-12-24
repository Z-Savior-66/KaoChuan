#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>

namespace security {

struct DebugProbeResult {
    bool pebDebugger = false;
    bool remoteDebugger = false;
    bool debugPort = false;
    bool debugObject = false;
    bool kernelDebugger = false;

    bool anyActiveDebugger() const {
        return pebDebugger || remoteDebugger || debugPort || debugObject || kernelDebugger;
    }
};

namespace detail {

inline std::string ToLowerAscii(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char>(std::tolower(c)));
    }
    return out;
}

inline bool ContainsAny(const std::string& haystack, std::initializer_list<const char*> needles) {
    for (const char* n : needles) {
        if (n && *n && haystack.find(n) != std::string::npos) return true;
    }
    return false;
}

// 依据主板/BIOS/产品串与 CPUID Hypervisor 品牌区分真实虚拟机与 Win11 VBS/WSL2 物理机。
inline std::string MatchVmFromHardwareStrings(std::string_view manufacturer,
                                              std::string_view product,
                                              std::string_view board,
                                              std::string_view bios,
                                              std::string_view hypervisorVendor) {
    const std::string mfg = ToLowerAscii(manufacturer);
    const std::string prod = ToLowerAscii(product);
    const std::string brd = ToLowerAscii(board);
    const std::string bio = ToLowerAscii(bios);
    const std::string hv = ToLowerAscii(hypervisorVendor);
    const std::string hw = mfg + " | " + prod + " | " + brd + " | " + bio;

    if (hv.find("vmware") != std::string::npos || hw.find("vmware") != std::string::npos) {
        return "vmware";
    }
    if (hv.find("vbox") != std::string::npos ||
        ContainsAny(hw, {"virtualbox", "innotek", "vbox"})) {
        return "vbox";
    }
    if (ContainsAny(hv, {"prl hyperv", "lrpepyh"}) || hw.find("parallels") != std::string::npos) {
        return "parallels";
    }
    if (ContainsAny(hv, {"kvmkvmkvm", "tcgtcg"}) ||
        ContainsAny(hw, {"qemu", "bochs", "standard pc (q35)", "standard pc (i440fx)", "kvm"})) {
        return "kvm";
    }
    if (hv.find("xenvmm") != std::string::npos || hw.find("xen") != std::string::npos) {
        return "xen";
    }

    // 物理机开启 Win11 VBS/HVCI/WSL2 时 CPUID 也会暴露 "Microsoft Hv"，
    // 必须结合硬件型号明确为 Hyper-V 来宾机时才判定为虚拟机。
    const bool hypervGuestProduct =
        prod.find("virtual machine") != std::string::npos ||
        bio.find("hyper-v") != std::string::npos;
    const bool microsoftHw =
        mfg.find("microsoft") != std::string::npos ||
        brd.find("microsoft") != std::string::npos;
    if (hypervGuestProduct && (microsoftHw || hv.find("microsoft hv") != std::string::npos)) {
        return "hyperv_guest";
    }

    return {};
}

inline std::string ReadBiosRegString(const wchar_t* valueName) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS", 0, KEY_READ, &key) !=
        ERROR_SUCCESS) {
        return {};
    }
    wchar_t buf[512] = {};
    DWORD bytes = sizeof(buf);
    DWORD type = 0;
    const LONG rc = RegQueryValueExW(key, valueName, nullptr, &type, reinterpret_cast<LPBYTE>(buf), &bytes);
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return {};
    buf[std::size(buf) - 1] = L'\0';
    const int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf, -1, out.data(), n - 1, nullptr, nullptr);
    return out;
}

inline std::string ReadHypervisorVendor() {
    int regs[4] = {};
    __cpuid(regs, 1);
    if ((regs[2] & (1 << 31)) == 0) return {};

    int hvRegs[4] = {};
    __cpuid(hvRegs, 0x40000000);
    char vendor[13] = {};
    std::memcpy(vendor + 0, &hvRegs[1], 4);
    std::memcpy(vendor + 4, &hvRegs[2], 4);
    std::memcpy(vendor + 8, &hvRegs[3], 4);
    vendor[12] = '\0';
    return std::string(vendor);
}

}  // namespace detail

// 仅采集明确的用户态/内核态调试器证据，排除易在正常系统产生误报的弱信号。
inline DebugProbeResult ProbeDebugEnvironment() {
    DebugProbeResult r;
    r.pebDebugger = (IsDebuggerPresent() != FALSE);

    BOOL remote = FALSE;
    if (CheckRemoteDebuggerPresent(GetCurrentProcess(), &remote) && remote != FALSE) {
        r.remoteDebugger = true;
    }

    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return r;

    using NtQueryInformationProcessFn = LONG(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    const auto pNtQueryInfoProc = reinterpret_cast<NtQueryInformationProcessFn>(
        GetProcAddress(ntdll, "NtQueryInformationProcess"));
    if (pNtQueryInfoProc) {
        ULONG_PTR debugPort = 0;
        ULONG retLen = 0;
        constexpr ULONG kProcessDebugPort = 7;
        if (pNtQueryInfoProc(GetCurrentProcess(), kProcessDebugPort, &debugPort, sizeof(debugPort), &retLen) >= 0 &&
            debugPort != 0) {
            r.debugPort = true;
        }

        HANDLE debugObj = nullptr;
        retLen = 0;
        constexpr ULONG kProcessDebugObjectHandle = 30;
        if (pNtQueryInfoProc(GetCurrentProcess(), kProcessDebugObjectHandle, &debugObj, sizeof(debugObj), &retLen) >= 0 &&
            debugObj != nullptr) {
            r.debugObject = true;
            CloseHandle(debugObj);
        }
    }

    using NtQuerySystemInformationFn = LONG(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
    const auto pNtQuerySysInfo = reinterpret_cast<NtQuerySystemInformationFn>(
        GetProcAddress(ntdll, "NtQuerySystemInformation"));
    if (pNtQuerySysInfo) {
        struct SystemKernelDebuggerInfo {
            BOOLEAN kernelDebuggerEnabled;
            BOOLEAN kernelDebuggerNotPresent;
        };
        SystemKernelDebuggerInfo kinfo{};
        ULONG retLen = 0;
        constexpr ULONG kSystemKernelDebuggerInformation = 0x23;
        if (pNtQuerySysInfo(kSystemKernelDebuggerInformation, &kinfo, sizeof(kinfo), &retLen) >= 0) {
            if (kinfo.kernelDebuggerEnabled && !kinfo.kernelDebuggerNotPresent) {
                r.kernelDebugger = true;
            }
        }
    }

    return r;
}

inline std::string DetectRealVirtualMachine() {
    const std::string mfg = detail::ReadBiosRegString(L"SystemManufacturer");
    const std::string prod = detail::ReadBiosRegString(L"SystemProductName");
    const std::string board = detail::ReadBiosRegString(L"BaseBoardManufacturer");
    const std::string bios = detail::ReadBiosRegString(L"BIOSVendor");
    const std::string hv = detail::ReadHypervisorVendor();
    return detail::MatchVmFromHardwareStrings(mfg, prod, board, bios, hv);
}

}  // namespace security
