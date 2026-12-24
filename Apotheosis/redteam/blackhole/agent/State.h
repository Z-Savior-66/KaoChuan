// P10 本地状态：让「重启 / 退出启动器 / 服务端暂时不可达」都不会丢掉已下发的黑洞，
// 同时把未送达的回执落盘重试，保证服务端一定能看到执行结果。
#pragma once

#include <string>
#include <vector>

namespace bh {

// 已落地的指令快照。DPAPI 封装后写 ProgramDataDir()\state.dat。
struct PersistedState {
    bool active = false;
    std::string punishId;
    std::string mode;      // hang | rst | empty | drip
    std::string note;
    int port = 0;
    bool wininet = true, winhttp = true, env = true, pac = true, divert = false, dns = false;
    bool task = true, runkey = true, service = false, watchdog = true;
    long long expireAt = 0;   // 0 = 跟随服务端，不本地自愈
    std::string layer;        // 最近一次成功落地的层次，用于回执重发
    // 自愈封顶：单次投放内 200 次或 7 天（先到者）即停止回写，避免无限拉锯。
    int heals = 0;
    long long healStart = 0;
    // 历史上解析到的授权服务器 IP（换网络/DNS 变更后仍要保留豁免，否则自己也被黑洞）。
    std::string serverIps;   // 逗号分隔
};

bool LoadState(PersistedState* out);
bool SaveState(const PersistedState& s);
bool ClearState();
bool StatePresent();

// 待送达回执：pull 周期里反复重试，直到服务端收下为止。
struct QueuedAck {
    std::string punishId;
    std::string detail;
};

std::vector<QueuedAck> LoadAcks();
bool SaveAcks(const std::vector<QueuedAck>& acks);
void QueueAck(const std::string& punishId, const std::string& detail);

}  // namespace bh
