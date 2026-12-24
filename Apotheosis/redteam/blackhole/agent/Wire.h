// 指令拉取与回执（WinHTTP + HMAC 信封，与授权协议同构）。
#pragma once

#include <string>
#include <vector>

namespace bh {

struct AgentConfig {
    std::string server;    // https://43.142.96.150:8443
    std::string session;   // s_...
    std::string secret;    // k3
    std::string hwid;
    int fallbackPort = 18080;
    bool divert = false;
    bool insecureTls = false;
    std::string pin;   // 服务端证书 sha256 指纹；填了就用固定证书校验
};

struct Directive {
    std::string kind;      // blackhole | release | degrade | none
    std::string punishId;
    std::string mode;      // hang | rst | empty | drip
    std::string note;
    int port = 0;
    bool wininet = true, winhttp = true, env = true, pac = true, divert = false, dns = false;
    bool task = true, runkey = true, service = false, watchdog = true;
    long long expireAt = 0;
    // 服务端下发的豁免清单（IP 或 CIDR）。为空的项由本机兜底：loopback + 授权服务器。
    std::vector<std::string> exempt;
};

// 从 server URL 解析出 IPv4（用于 WinDivert 豁免，否则断网后拉不到解除指令）
std::string ServerIPv4(const std::string& serverUrl);

// 把服务端下发的 exempt 项（可能是 IP、CIDR、host:port 或主机名）规整成
// WinDivert 过滤器可用的 IPv4 或 CIDR；无法解析时返回空串。
std::string NormalizeExempt(const std::string& entry);

bool LoadConfig(AgentConfig* cfg, std::string* error);
bool SaveConfig(const AgentConfig& cfg);

bool PullDirectives(const AgentConfig& cfg, std::vector<Directive>* out, std::string* error);
bool PostAck(const AgentConfig& cfg, const std::string& punishId, const std::string& detail);

}  // namespace bh
