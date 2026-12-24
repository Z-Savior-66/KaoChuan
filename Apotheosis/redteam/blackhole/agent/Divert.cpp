// 全流量层：WinDivert 只收不发 = 丢弃。
// 关键：**不在导入表里依赖 WinDivert.dll**，运行时 LoadLibrary。
// 否则客户机一旦缺这个 DLL，整个 agent 起不来（L1 代理层也跟着废掉）。
#include "Divert.h"

#include <windows.h>

#include <string>
#include <thread>
#include <vector>

#include "Common.h"

namespace bh {
namespace {

using WinDivertOpenFn = HANDLE(WINAPI*)(const char*, int, INT16, UINT64);
using WinDivertRecvFn = BOOL(WINAPI*)(HANDLE, void*, UINT, UINT*, void*);
using WinDivertSetParamFn = BOOL(WINAPI*)(HANDLE, int, UINT64);
using WinDivertCloseFn = BOOL(WINAPI*)(HANDLE);

constexpr int kLayerNetwork = 0;
constexpr int kParamQueueTime = 1;
constexpr int kParamQueueSize = 2;

struct Api {
    HMODULE module = nullptr;
    WinDivertOpenFn open = nullptr;
    WinDivertRecvFn recv = nullptr;
    WinDivertSetParamFn setParam = nullptr;
    WinDivertCloseFn close = nullptr;

    bool Load() {
        if (module) return true;
        // 优先加载改名后的副本（包里随附，避免直接被按名字识别）
        module = LoadLibraryW(L"wdnet.dll");
        if (!module) module = LoadLibraryW(L"WinDivert.dll");
        if (!module) return false;
        open = reinterpret_cast<WinDivertOpenFn>(GetProcAddress(module, "WinDivertOpen"));
        recv = reinterpret_cast<WinDivertRecvFn>(GetProcAddress(module, "WinDivertRecv"));
        setParam = reinterpret_cast<WinDivertSetParamFn>(GetProcAddress(module, "WinDivertSetParam"));
        close = reinterpret_cast<WinDivertCloseFn>(GetProcAddress(module, "WinDivertClose"));
        return open && recv && setParam && close;
    }
};

Api g_api;
std::thread g_thread;
HANDLE g_handle = INVALID_HANDLE_VALUE;
std::atomic<bool> g_alive{false};

}  // namespace

bool StartDivertDrop(const std::string& filter, std::atomic<bool>* stop, std::string* error) {
    if (g_handle != INVALID_HANDLE_VALUE && g_alive.load()) return true;
    if (!g_api.Load()) {
        if (error) *error = "windivert_dll_missing";
        return false;
    }
    g_handle = g_api.open(filter.c_str(), kLayerNetwork, 0, 0);
    if (g_handle == INVALID_HANDLE_VALUE) {
        if (error) *error = "divert_open_failed_" + std::to_string(GetLastError());
        return false;
    }
    g_api.setParam(g_handle, kParamQueueTime, 2000);
    g_api.setParam(g_handle, kParamQueueSize, 8192);
    g_alive.store(true);

    Log("divert started: " + filter);
    g_thread = std::thread([stop] {
        std::vector<unsigned char> packet(0xFFFF);
        unsigned char address[64] = {};
        UINT len = 0;
        // 只 recv 不 send：进来的包直接消失。
        while (!stop->load()) {
            if (!g_api.recv(g_handle, packet.data(), (UINT)packet.size(), &len, address)) {
                if (GetLastError() == ERROR_NO_DATA) continue;
                // 驱动被卸载 / 句柄失效 / 网卡栈重建：标记失效，交给看门狗重开。
                break;
            }
        }
        g_alive.store(false);
    });
    return true;
}

bool DivertRunning() {
    return g_handle != INVALID_HANDLE_VALUE && g_alive.load();
}

void StopDivert() {
    if (g_handle != INVALID_HANDLE_VALUE && g_api.close) {
        g_api.close(g_handle);
        g_handle = INVALID_HANDLE_VALUE;
    }
    g_alive.store(false);
    if (g_thread.joinable()) g_thread.join();
}

}  // namespace bh
