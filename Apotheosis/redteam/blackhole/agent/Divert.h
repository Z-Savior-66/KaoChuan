// 全流量层：WinDivert 只收不发 = 丢弃。没装 SDK 时编译成空实现。
#pragma once

#include <atomic>
#include <string>

namespace bh {

// 返回 false 表示当前构建没有 WinDivert 支持或驱动加载失败。
bool StartDivertDrop(const std::string& filter, std::atomic<bool>* stop, std::string* error);
void StopDivert();
// 全流量层是否仍在有效运行（驱动被卸载、网卡切换、句柄失效都会变 false）。
bool DivertRunning();

}  // namespace bh
