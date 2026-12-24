// 主程序闸门 + 模型保险库 + 运行期防静态/动态篡改守卫。
//
//  - StartupGate: 统一启动授权、完整性校验、会话租约封装与后台守卫启动
//  - AdoptSessionFromCommandLine: 接收启动器会话
//  - VerifySession: 在线复核会话并刷新运行期加密租约
//  - VerifyRuntimeGate / DeriveOutputMask: 业务耦合的运行期完整性/反调试/租约校验
//  - DecryptModel: 校验 APOM 并在内存解密
//
// 这套代码只依赖 Win32 + CNG + WinHTTP，不引 Qt，方便保护与单测。
#pragma once

#include <string>
#include <vector>
#include <cstdint>

namespace license {

// 启动时第一件事：解析 --session 并读同目录 license.ini。
bool AdoptSessionFromCommandLine(int argc, char** argv);
// Remove only legacy plaintext model files in the application's decrypted cache.
bool CleanLegacyModelCacheAt(const std::wstring& appDir);

// 向服务端复核会话；网络不可用时拒绝。
bool VerifySession(std::string* error = nullptr, int* sessionTtlSeconds = nullptr);

// 统一启动闸门（受 VMP Ultra 保护）：清理旧缓存、校验镜像与调试器、接管会话、完成启动鉴权并启动后台守卫。
bool StartupGate(int argc, char** argv, int* sessionTtlSeconds = nullptr);

// 停止后台完整性守卫线程（正常退出前调用）。
void StopRuntimeWatchdog();

// 运行期分布式防篡改/反调试/租约校验（供推理会话、自瞄循环、模型授权等关键路径调用）。
bool VerifyRuntimeGate(std::uint32_t siteTag, bool deepCheck = false);

// 业务耦合掩码：仅在会话保险库完整、未过期、未触发篡改/调试时返回预期掩码。
constexpr std::uint64_t ExpectedOutputMask(std::uint32_t salt) {
    return (static_cast<std::uint64_t>(0xA55A3C3Cu ^ salt) << 32) |
           static_cast<std::uint64_t>(0x5AA5C3C3u ^ (salt * 2654435761u));
}
std::uint64_t DeriveOutputMask(std::uint32_t salt);

// 心跳结果处置与租约吊销（受 VMP Ultra 保护）。
void RevokeRuntimeLease();
bool ApplyHeartbeatPolicyResult(bool authorized, int sessionTtlSeconds,
                                const std::string& error,
                                unsigned* consecutiveFailures, unsigned failureLimit);
void NotifySessionExpired(const std::string& stage, const std::string& error);

// 是否已触发静默自毁倒计时（用于让核心循环立即静默停摆）。
bool IsRuntimePoisoned();

// 零帧率开销输出门控（VMP Mutation）：校验运行期保险库缓存状态与服务端 degrade 降级位。
bool ApplyRuntimeOutputGate(bool isTrigger);

const std::string& SessionId();

// 保留现有路径，兼容旧调用方。
std::string ResolveModelPath(const std::string& configuredName);
bool DecryptModel(const std::string& path, std::vector<uint8_t>* plain);
bool VerifyModelAuthorization(const std::string& path, std::string* error = nullptr);

}  // namespace license
