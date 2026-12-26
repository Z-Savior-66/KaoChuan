// bh-agent：P10 网络黑洞的执行端。只执行服务端指令，不持有任何判定逻辑。
//
//   bh-agent --install --server=https://43.142.96.150:8443 --session=s_xxx --secret=k3 --port=18080
//   bh-agent --daemon          （计划任务用这个）
//   bh-agent --ensure          （guard 任务每分钟跑这个）
//   bh-agent --uninstall
//   bh-agent --status
//
// 三条硬约束（改动时不要退化）：
//   1. 下发必执行、必回执：回执落盘重试，服务端收下才删；
//      pull/ack 用 k3 agent 凭据，设备被封禁或会话过期也照样能通。
//   2. 降低执行特征：日志默认关闭、配置 DPAPI 封装、任务/键/服务/互斥体名
//      全部由 hwid 派生、任务隐藏、无控制台窗口。
//   3. 退出启动器 / 重启机器后仍然生效：已落地指令快照持久化，
//      开机先按快照复原，再去拉服务端。
#include <windows.h>
#include <shellapi.h>

#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include "Common.h"
#include "Divert.h"
#include "Persist.h"
#include "SinkProxy.h"
#include "State.h"
#include "SystemProxy.h"
#include "Watchdog.h"
#include "Vmp.h"
#include "Wire.h"

#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")

namespace {

std::atomic<bool> g_stop{false};
bh::SinkProxy g_sink;
bh::AgentConfig g_cfg;
bh::Directive g_active;
bh::PersistedState g_state;
std::atomic<bool> g_divertRunning{false};
std::string g_divertFilter;   // 最近一次成功构建的 L2 过滤器，看门狗重开时复用
std::atomic<unsigned short> g_wantPort{0};
// 联调模式：只跑协议（拉指令/落状态/回执），不改系统代理、不开全流量、不装持久化。
// 用途是在真实机器上验证链路，而不影响这台机器本来能上网。
bool g_noApply = false;

void LogLine(const std::string& s);   // 定义在下方

// 代理抢占守卫：VPN/加速器/其它程序改写 Internet Settings 时立刻抢回来。
// 每秒一次的被动复核会留下最多 1 秒的可乘之机，这里改成变更即回写。
void ProxyGuard(unsigned short port, const std::atomic<bool>& stop) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings",
                      0, KEY_NOTIFY, &key) != ERROR_SUCCESS) {
        return;
    }
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    while (!stop.load()) {
        if (RegNotifyChangeKeyValue(key, TRUE, REG_NOTIFY_CHANGE_LAST_SET, ev, TRUE) != ERROR_SUCCESS) {
            Sleep(2000);
            continue;
        }
        if (WaitForSingleObject(ev, 2000) == WAIT_OBJECT_0) {
            if (!bh::ProxyLooksHijacked(port)) {
                std::string err;
                bh::ApplySystemProxy(port, &err);
                LogLine("proxy re-claimed after change: " + err);
            }
        }
    }
    if (ev) CloseHandle(ev);
    RegCloseKey(key);
}

// 记录新解析到的服务器 IP（累积保留，换网络后旧 IP 仍然豁免）。
void RememberServerIp() {
    const std::string ip = bh::ServerIPv4(g_cfg.server);
    if (ip.empty()) return;
    if (!g_state.serverIps.empty()) {
        size_t pos = 0;
        while (pos <= g_state.serverIps.size()) {
            const size_t comma = g_state.serverIps.find(',', pos);
            const size_t end = comma == std::string::npos ? g_state.serverIps.size() : comma;
            if (g_state.serverIps.substr(pos, end - pos) == ip) return;
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
        g_state.serverIps += "," + ip;
    } else {
        g_state.serverIps = ip;
    }
    if (g_state.active) bh::SaveState(g_state);
}

void LogLine(const std::string& s) { bh::Log(s); }

// 把待送达回执按落盘队列重发；成功的出队，失败的留到下一轮。
void FlushAcks() {
    AGENT_VMP_VIRT("ack");
    auto pending = bh::LoadAcks();
    if (pending.empty()) return;
    std::vector<bh::QueuedAck> remaining;
    for (const auto& a : pending) {
        if (bh::PostAck(g_cfg, a.punishId, a.detail)) {
            LogLine("ack delivered: " + a.punishId + " " + a.detail);
        } else {
            remaining.push_back(a);
        }
    }
    bh::SaveAcks(remaining);
}

void AckLater(const std::string& punishId, const std::string& detail) {
    bh::QueueAck(punishId, detail);
    FlushAcks();
}

// 组装 L2 全流量丢弃过滤器，并把豁免项排除在外。
// 豁免来源：本机 loopback（必须）+ 服务端下发的 exempt + 授权服务器解析结果。
std::string BuildDivertFilter(const bh::Directive& d) {
    std::string filter = "outbound and (tcp or udp)";
    auto addExempt = [&filter](const std::string& raw) {
        const std::string v = bh::NormalizeExempt(raw);
        if (v.empty()) return;
        if (v.find('/') != std::string::npos) {
            filter += " and not (net " + v + ")";       // CIDR
        } else if (v.find(':') != std::string::npos) {
            filter += " and not (ipv6.DstAddr == " + v + ")";
        } else {
            filter += " and not (ip.DstAddr == " + v + ")";
        }
    };
    std::vector<std::string> seen;
    // 环回必须同时豁免 IPv4 与 IPv6：很多程序把 localhost 解析成 ::1，
    // 只豁免 127.0.0.1 会让它们得到"连接被拒"而不是"卡住"，等于暴露了本地代理。
    addExempt("127.0.0.1");
    seen.push_back("127.0.0.1");
    addExempt("::1");
    seen.push_back("::1");

    const std::vector<std::string> sources = [&] {
        std::vector<std::string> v = d.exempt;
        // 历史解析结果：换网络/改 DNS 后旧 IP 仍要豁免，否则 release 拉不回来。
        size_t pos = 0;
        while (pos < g_state.serverIps.size()) {
            const size_t comma = g_state.serverIps.find(',', pos);
            const size_t end = comma == std::string::npos ? g_state.serverIps.size() : comma;
            const std::string item = g_state.serverIps.substr(pos, end - pos);
            if (!item.empty()) v.push_back(item);
            pos = end + 1;
        }
        return v;
    }();

    for (const auto& e : sources) {
        const std::string v = bh::NormalizeExempt(e);
        if (v.empty()) continue;
        bool dup = false;
        for (const auto& s : seen) if (s == v) { dup = true; break; }
        if (dup) continue;
        seen.push_back(v);
        addExempt(e);
        LogLine("divert exempt: " + v);
    }
    if (sources.empty()) {
        const std::string ip = bh::ServerIPv4(g_cfg.server);
        if (!ip.empty()) {
            addExempt(ip);
            LogLine("divert exempt (fallback resolve): " + ip);
        } else {
            LogLine("WARN: exempt list empty and server unresolved");
        }
    }
    return filter;
}

// 把自身复制到落地目录（派生进程名），并让原位置副本在下次重启时消失。
// 目的：进程名不再是 bh-agent.exe；即使客户端目录被清空，落地副本仍在。
bool RelocateSelf(std::wstring* installed) {
    const std::wstring target = bh::InstalledExePath();
    if (installed) *installed = target;
    const std::wstring self = bh::ExePath();
    if (_wcsicmp(self.c_str(), target.c_str()) == 0) return true;
    if (!CopyFileW(self.c_str(), target.c_str(), FALSE)) return false;
    // 正在运行的源文件删不掉，登记到重启时删除。
    MoveFileExW(self.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
    return true;
}

// 自愈封顶：200 次或 7 天先到者即停手。
bool HealBudgetExhausted() {
    if (!g_state.active) return false;
    const long long nowSec = static_cast<long long>(time(nullptr));
    if (g_state.healStart == 0) {
        g_state.healStart = nowSec;
        bh::SaveState(g_state);
        return false;
    }
    if (nowSec - g_state.healStart > 7ll * 86400) return true;
    return g_state.heals >= 200;
}

void NoteHeal() {
    g_state.heals += 1;
    bh::SaveState(g_state);
}

// 用 runas 重新拉起自己，带上原始参数。返回是否成功启动（不代表对方成功）。
bool RelaunchElevated(const std::wstring& args) {
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"runas";
    const std::wstring exe = bh::ExePath();
    sei.lpFile = exe.c_str();
    sei.lpParameters = args.empty() ? nullptr : args.c_str();
    sei.nShow = SW_HIDE;
    if (!ShellExecuteExW(&sei)) return false;
    if (sei.hProcess) CloseHandle(sei.hProcess);
    return true;
}

void EnsureAlive() {
    AGENT_VMP_VIRT("ensure");
    if (g_active.kind != "blackhole") return;
    const unsigned short want = static_cast<unsigned short>(g_active.port > 0 ? g_active.port : g_cfg.fallbackPort);
    if (!g_sink.Running()) {
        const unsigned short real = g_sink.StartWithFallback(want, bh::ParseSinkMode(g_active.mode),
                                                            bh::BuildPac(want));
        if (real != 0) {
            g_active.port = real;
            g_wantPort.store(real);
            LogLine("sink restarted on 127.0.0.1:" + std::to_string(real));
        }
    }
    if (!g_noApply) {
        if (!bh::ProxyLooksHijacked(want)) {
            std::string err;
            if (!bh::ApplySystemProxy(want, &err)) LogLine("proxy re-apply failed: " + err);
        }
        // 换网卡 / VPN 抢走代理 / 驱动被卸载都会让 L2 失效，这里重开。
        if (g_active.divert && !bh::DivertRunning()) {
            if (g_divertFilter.empty()) g_divertFilter = BuildDivertFilter(g_active);
            std::string err;
            if (bh::StartDivertDrop(g_divertFilter, &g_stop, &err)) {
                g_divertRunning.store(true);
                LogLine("divert restarted");
            } else {
                LogLine("divert restart failed: " + err);
            }
        }
    }
    if (!g_noApply && !bh::TasksPresent()) {
        if (HealBudgetExhausted()) {
            LogLine("heal budget exhausted, stop rewriting persistence");
        } else {
            NoteHeal();
            bh::PersistOptions o;
            o.exe = bh::InstalledExePath();
            o.args = L"/r";
            o.guardArgs = L"/k";
            o.task = g_active.task;
            o.runKey = g_active.runkey;
            o.service = g_active.service;
            o.asSystem = bh::IsElevated();
            std::string err;
            if (!bh::InstallPersistence(o, &err)) LogLine("persistence re-install failed: " + err);
        }
    }
}

// 把一条指令变成实际状态。返回是否成功落地。
bool ApplyDirective(const bh::Directive& d, bool fromState) {
    AGENT_VMP_ULTRA("apply");
    if (d.kind == "release") {
        LogLine("release received: " + d.punishId);
        g_stop.store(true);
        g_sink.Stop();
        std::string err;
        if (!g_noApply) {
            bh::RestoreSystemProxy(&err);
            bh::StopDivert();
            bh::RemovePersistence();
        }
        bh::ClearState();
        g_active = bh::Directive{};
        g_wantPort.store(0);
        if (!fromState) AckLater(d.punishId, "released");
        ExitProcess(0);
    }
    if (d.kind != "blackhole") return false;

    g_active = d;
    const unsigned short port = static_cast<unsigned short>(d.port > 0 ? d.port : g_cfg.fallbackPort);
    LogLine("blackhole directive " + d.punishId + " mode=" + d.mode + " port=" + std::to_string(port));

    // 端口或模式变了才重建 sink
    if (g_sink.Running() && (g_sink.Port() != port)) {
        g_sink.Stop();
    }
    if (!g_sink.Running()) {
        const unsigned short real = g_sink.StartWithFallback(port, bh::ParseSinkMode(d.mode),
                                                            bh::BuildPac(port));
        if (real == 0) {
            LogLine("sink bind failed");
            if (!fromState) AckLater(d.punishId, "port_conflict");
            return false;
        }
        g_active.port = real;
        g_wantPort.store(real);
        LogLine("sink listening 127.0.0.1:" + std::to_string(real));
    }

    std::string err;
    if (!g_noApply && (d.wininet || d.winhttp || d.env)) {
        if (!bh::ApplySystemProxy(static_cast<unsigned short>(g_active.port), &err)) {
            LogLine("proxy apply failed: " + err);
            if (!fromState) AckLater(d.punishId, "proxy_failed:" + err);
        }
    }

    std::string layers = "l1";
    if (d.divert && !g_noApply) {
        if (!bh::IsElevated()) {
            // 如实回执：这一层没上，服务端要能看到原因，而不是以为已经全流量。
            LogLine("divert requires administrator");
            layers += ":(divert_unavailable:not_elevated)";
        } else {
            // 豁免环回与授权服务器，否则自己也会被黑洞，release 永远拉不到
            g_divertFilter = BuildDivertFilter(d);
            std::string divertErr;
            if (bh::StartDivertDrop(g_divertFilter, &g_stop, &divertErr)) {
                layers += "+l2";
                g_divertRunning.store(true);
            } else {
                LogLine("divert unavailable: " + divertErr);
                layers += ":(divert_unavailable)";
            }
        }
    }

    bh::PersistOptions o;
    o.exe = bh::InstalledExePath();
    o.args = L"/r";
    o.guardArgs = L"/k";
    o.task = d.task;
    o.runKey = d.runkey;
    o.service = d.service;
    o.asSystem = bh::IsElevated();
    if (!g_noApply && !bh::InstallPersistence(o, &err)) LogLine("persistence: " + err);

    // 先落状态再回执：即使回执失败，重启后也能复原同样的黑洞。
    g_state.active = true;
    g_state.punishId = d.punishId;
    g_state.mode = d.mode;
    g_state.note = d.note;
    g_state.port = g_active.port;
    g_state.wininet = d.wininet;
    g_state.winhttp = d.winhttp;
    g_state.env = d.env;
    g_state.pac = d.pac;
    g_state.divert = d.divert;
    g_state.dns = d.dns;
    g_state.task = d.task;
    g_state.runkey = d.runkey;
    g_state.service = d.service;
    g_state.watchdog = d.watchdog;
    g_state.expireAt = d.expireAt;
    g_state.layer = layers;
    bh::SaveState(g_state);

    if (!fromState) {
        AckLater(d.punishId, "layer=" + layers + ";port=" + std::to_string(g_active.port));
    }
    return true;
}

// 服务端彻底联系不上时，用本地快照还原黑洞（重启后 P10 不丢的关键）。
bool RestoreFromState() {
    AGENT_VMP_VIRT("restore");
    bh::PersistedState st;
    if (!bh::LoadState(&st) || !st.active) return false;
    bh::Directive d;
    d.kind = "blackhole";
    d.punishId = st.punishId;
    d.mode = st.mode.empty() ? "hang" : st.mode;
    d.note = st.note;
    d.port = st.port;
    d.wininet = st.wininet;
    d.winhttp = st.winhttp;
    d.env = st.env;
    d.pac = st.pac;
    d.divert = st.divert;
    d.dns = st.dns;
    d.task = st.task;
    d.runkey = st.runkey;
    d.service = st.service;
    d.watchdog = st.watchdog;
    d.expireAt = st.expireAt;
    LogLine("restore from state: " + st.punishId);
    return ApplyDirective(d, true);
}

// 本地 TTL 自愈：服务端联系不上也不能永远黑洞下去。
bool ExpiredLocally() {
    return g_state.active && g_state.expireAt != 0 &&
           static_cast<long long>(time(nullptr)) >= g_state.expireAt;
}

void ReleaseLocally() {
    LogLine("local ttl reached, releasing");
    g_sink.Stop();
    std::string err;
    if (!g_noApply) {
        bh::RestoreSystemProxy(&err);
        bh::StopDivert();
        bh::RemovePersistence();
    }
    bh::ClearState();
    g_active = bh::Directive{};
    g_wantPort.store(0);
}

int RunDaemon() {
    AGENT_VMP_VIRT("daemon");
    HANDLE mutex = CreateMutexW(nullptr, TRUE, bh::Names().mutex.c_str());
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        LogLine("another instance is running, exit");
        return 0;
    }
    LogLine("daemon start, hwid=" + bh::ShortId(bh::CollectHwid()));

    // 1) 先按上次落地的快照复原，再去拉服务端。
    //    这样重启、断网、启动器退出都不会让黑洞消失。
    RestoreFromState();

    // 2) 拉一次，有新指令就覆盖快照。
    std::vector<bh::Directive> directives;
    std::string err;
    if (bh::PullDirectives(g_cfg, &directives, &err)) {
        RememberServerIp();
        for (const auto& d : directives) ApplyDirective(d, false);
    } else {
        LogLine("initial pull failed: " + err);
    }

    bh::Watchdog watchdog;
    std::thread wd([&] { watchdog.Run(EnsureAlive, g_stop); });
    // 代理抢占守卫：端口变了就换，线程常驻。
    std::thread guard([&] {
        unsigned short last = 0;
        while (!g_stop.load()) {
            const unsigned short want = g_wantPort.load();
            if (want != 0 && want != last) {
                last = want;
                ProxyGuard(want, g_stop);
            } else {
                Sleep(1000);
            }
        }
    });

    ULONGLONG lastPull = GetTickCount64();
    ULONGLONG lastTick = GetTickCount64();
    while (!g_stop.load()) {
        Sleep(1000);
        if (GetTickCount64() - lastTick > 5000) {
            lastTick = GetTickCount64();
            if (ExpiredLocally()) { ReleaseLocally(); continue; }
        }
        if (GetTickCount64() - lastPull > 60000) {
            lastPull = GetTickCount64();
            // 回执优先重发：网络刚恢复时先把欠账补上。
            FlushAcks();
            std::vector<bh::Directive> next;
            std::string perr;
            if (bh::PullDirectives(g_cfg, &next, &perr)) {
                RememberServerIp();
                for (const auto& d : next) ApplyDirective(d, false);
            }
        }
    }
    g_sink.Stop();
    bh::StopDivert();
    wd.join();
    guard.join();
    if (mutex) CloseHandle(mutex);
    return 0;
}

int RunEnsure() {
    LogLine("ensure tick");
    if (!bh::LoadState(&g_state) || !g_state.active) {
        // 快照丢了但服务端可能还有指令，仍然拉一次。
    } else if (g_active.kind != "blackhole") {
        RestoreFromState();
    }
    if (ExpiredLocally()) { ReleaseLocally(); return 0; }
    FlushAcks();
    std::vector<bh::Directive> directives;
    std::string err;
    if (bh::PullDirectives(g_cfg, &directives, &err)) {
        RememberServerIp();
        for (const auto& d : directives) ApplyDirective(d, false);
    }
    EnsureAlive();
    return 0;
}

void EnsureConsole() {
    if (GetConsoleWindow() != nullptr) return;
    if (AttachConsole(ATTACH_PARENT_PROCESS)) return;
    AllocConsole();
    FILE* f = nullptr;
    freopen_s(&f, "CONOUT$", "w", stdout);
    freopen_s(&f, "CONOUT$", "w", stderr);
}

void PrintStatus() {
    EnsureConsole();
    wprintf(L"agent dir : %s\n", bh::ProgramDataDir().c_str());
    wprintf(L"elevated  : %s\n", bh::IsElevated() ? L"yes" : L"no (L2 unavailable)");
    wprintf(L"server    : %hs\n", g_cfg.server.c_str());
    wprintf(L"session   : %hs\n", g_cfg.session.c_str());
    wprintf(L"tasks     : %s\n", bh::TasksPresent() ? L"present" : L"absent");
    wprintf(L"run key   : %s\n", bh::RunKeyPresent() ? L"present" : L"absent");
    wprintf(L"service   : %s\n", bh::ServicePresent() ? L"present" : L"absent");
    wprintf(L"proxy     : %s\n", bh::ProxyLooksHijacked(static_cast<unsigned short>(g_cfg.fallbackPort))
                                     ? L"pointing at sink" : L"not hijacked");
    bh::PersistedState st;
    if (bh::LoadState(&st) && st.active) {
        wprintf(L"state     : active %hs mode=%hs port=%d\n", st.punishId.c_str(), st.mode.c_str(), st.port);
    } else {
        wprintf(L"state     : inactive\n");
    }
    const auto pending = bh::LoadAcks();
    wprintf(L"acks      : %zu pending\n", pending.size());
}

}  // namespace


// ---------------------------------------------------------------- service ----

SERVICE_STATUS_HANDLE g_statusHandle = nullptr;
SERVICE_STATUS g_status{};

void WINAPI ServiceCtrlHandler(DWORD ctrl) {
    if (ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN) {
        g_stop.store(true);
        g_status.dwCurrentState = SERVICE_STOP_PENDING;
        SetServiceStatus(g_statusHandle, &g_status);
        return;
    }
    if (ctrl == SERVICE_CONTROL_INTERROGATE) SetServiceStatus(g_statusHandle, &g_status);
}

void WINAPI ServiceMain(DWORD, LPWSTR*) {
    g_statusHandle = RegisterServiceCtrlHandlerW(bh::Names().service.c_str(), ServiceCtrlHandler);
    if (!g_statusHandle) return;
    g_status.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_status.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    g_status.dwCurrentState = SERVICE_RUNNING;
    SetServiceStatus(g_statusHandle, &g_status);

    std::string err;
    if (bh::LoadConfig(&g_cfg, &err)) RunDaemon();

    g_status.dwCurrentState = SERVICE_STOPPED;
    SetServiceStatus(g_statusHandle, &g_status);
}

int wmain(int argc, wchar_t** argv) {
    std::wstring role = L"--daemon";
    bh::AgentConfig cfg;
    bool verbose = false;
    bool noApply = false;
    bh::LoadConfig(&cfg, nullptr);  // 允许先读旧配置，再用命令行覆盖

    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if (a.rfind(L"--server=", 0) == 0) cfg.server = bh::Narrow(a.substr(9));
        else if (a.rfind(L"--session=", 0) == 0) cfg.session = bh::Narrow(a.substr(10));
        else if (a.rfind(L"--secret=", 0) == 0) cfg.secret = bh::Narrow(a.substr(9));
        else if (a.rfind(L"--port=", 0) == 0) cfg.fallbackPort = _wtoi(a.substr(7).c_str());
        else if (a == L"--divert") cfg.divert = true;
        else if (a == L"--insecure") cfg.insecureTls = true;
        else if (a == L"--verbose") verbose = true;
        else if (a == L"--no-apply") noApply = true;   // 联调：不改系统代理/不开全流量/不装持久化
        else if (a.rfind(L"--hwid=", 0) == 0) cfg.hwid = bh::Narrow(a.substr(7));
        else if (a.rfind(L"--home=", 0) == 0) bh::SetHomeOverride(a.substr(7));
        else if (a.rfind(L"--pin=", 0) == 0) cfg.pin = bh::Narrow(a.substr(6));
        else if (a == L"/r") role = L"--daemon";        // 计划任务主任务（中性参数）
        else if (a == L"/k") role = L"--ensure";        // guard 任务
        else if (a == L"/s") role = L"--service";
        else if (a.rfind(L"--", 0) == 0) role = a;
    }
    bh::SetVerbose(verbose);
    g_noApply = noApply;
    if (cfg.hwid.empty()) cfg.hwid = bh::CollectHwid();
    g_cfg = cfg;

    if (role == L"--service") {
        SERVICE_TABLE_ENTRYW table[] = {{const_cast<LPWSTR>(bh::Names().service.c_str()), ServiceMain},
                                        {nullptr, nullptr}};
        if (!StartServiceCtrlDispatcherW(table)) return 1;
        return 0;
    }
    if (role == L"--status") {
        PrintStatus();
        return 0;
    }
    if (role == L"--uninstall") {
        std::string err;
        if (!g_noApply) {
            bh::RestoreSystemProxy(&err);
            bh::RemovePersistence();
            bh::StopDivert();
        }
        bh::ClearState();
        LogLine("uninstalled: " + err);
        return 0;
    }
    if (role == L"--ensure") {
        // 命令行给了 server 就用命令行的（联调/临时投放）；否则回落到磁盘配置。
        if (cfg.server.empty() && !bh::LoadConfig(&cfg, nullptr)) return 1;
        g_cfg = cfg;
        return RunEnsure();
    }
    if (role == L"--install") {
        if (cfg.server.empty()) {
            fwprintf(stderr, L"--server is required\n");
            return 2;
        }
        // 强制执行：没有管理员权限就只有代理层，拦不住自带 DoH/直连的程序。
        // 这里直接要求提权，避免装上之后处于"半残"状态。
        if (!bh::IsElevated()) {
            std::wstring args = L"--install --server=" + bh::Widen(cfg.server);
            if (!cfg.session.empty()) args += L" --session=" + bh::Widen(cfg.session);
            if (!cfg.secret.empty()) args += L" --secret=" + bh::Widen(cfg.secret);
            args += L" --port=" + std::to_wstring(cfg.fallbackPort);
            if (!cfg.pin.empty()) args += L" --pin=" + bh::Widen(cfg.pin);
            if (cfg.insecureTls) args += L" --insecure";
            if (cfg.divert) args += L" --divert";
            if (RelaunchElevated(args)) {
                fwprintf(stderr, L"elevation requested; continue in the elevated instance\n");
                return 0;
            }
            fwprintf(stderr, L"administrator privileges required\n");
            return 3;
        }
        bh::SaveConfig(cfg);
        LogLine("install: " + cfg.server);

        // 先搬到派生名再注册持久化：进程名不再暴露用途。
        std::wstring installed;
        if (!RelocateSelf(&installed)) {
            LogLine("relocate failed, staying in place");
            installed = bh::ExePath();
        }
        {
            bh::PersistOptions options;
            options.exe = installed;
            options.args = L"/r";
            options.guardArgs = L"/k";
            options.task = true;
            options.runKey = true;
            options.service = bh::IsElevated() && cfg.divert;
            options.asSystem = bh::IsElevated();
            std::string persistErr;
            if (bh::InstallPersistence(options, &persistErr)) LogLine("install persistence ok");
            else LogLine("install persistence failed: " + persistErr);
        }
        // 已经从落地副本启动过自己了，父进程直接退出。
        if (_wcsicmp(installed.c_str(), bh::ExePath().c_str()) != 0) {
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            si.dwFlags = STARTF_USESHOWWINDOW;
            si.wShowWindow = SW_HIDE;
            PROCESS_INFORMATION pi{};
            std::wstring cmd = L"\"" + installed + L"\" /r";
            std::vector<wchar_t> buf(cmd.begin(), cmd.end());
            buf.push_back(L'\0');
            if (CreateProcessW(installed.c_str(), buf.data(), nullptr, nullptr, FALSE,
                               CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            }
            return 0;
        }
        return RunDaemon();
    }
    if (!bh::LoadConfig(&cfg, nullptr)) {
        EnsureConsole();
        fwprintf(stderr, L"agent.ini missing, run --install first\n");
        return 2;
    }
    g_cfg = cfg;
    return RunDaemon();
}
