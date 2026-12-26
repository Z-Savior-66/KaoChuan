#include "State.h"

#include <windows.h>

#include <string>
#include <vector>

#include "Common.h"

namespace bh {
namespace {

std::wstring StatePath() { return ProgramDataDir() + L"\\state.dat"; }
std::wstring AckPath()   { return ProgramDataDir() + L"\\ack.dat"; }

std::string Bool(bool v) { return v ? "1" : "0"; }
bool AsBool(const std::string& v) { return v == "1" || v == "true"; }

// 落盘都走 DPAPI：文件被拷走也读不出指令内容与会话。
bool WriteSealed(const std::wstring& path, const std::string& plain) {
    std::string sealedBlob;
    if (!ProtectBlob(plain, &sealedBlob)) return false;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_HIDDEN, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool ok = WriteFile(f, sealedBlob.data(), static_cast<DWORD>(sealedBlob.size()), &written, nullptr) != FALSE;
    CloseHandle(f);
    return ok;
}

bool ReadSealed(const std::wstring& path, std::string* plain) {
    std::string raw;
    if (!ReadTextFile(path, raw) || raw.empty()) return false;
    return UnprotectBlob(raw, plain);
}

}  // namespace

bool StatePresent() {
    return GetFileAttributesW(StatePath().c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool LoadState(PersistedState* out) {
    std::string ini;
    if (!ReadSealed(StatePath(), &ini)) return false;
    if (IniGet(ini, "active") != "1") return false;
    out->active    = true;
    out->punishId  = IniGet(ini, "punish");
    out->mode      = IniGet(ini, "mode", "hang");
    out->note      = IniGet(ini, "note");
    out->port      = atoi(IniGet(ini, "port", "0").c_str());
    out->wininet   = AsBool(IniGet(ini, "wininet", "1"));
    out->winhttp   = AsBool(IniGet(ini, "winhttp", "1"));
    out->env       = AsBool(IniGet(ini, "env", "1"));
    out->pac       = AsBool(IniGet(ini, "pac", "1"));
    out->divert    = AsBool(IniGet(ini, "divert", "0"));
    out->dns       = AsBool(IniGet(ini, "dns", "0"));
    out->task      = AsBool(IniGet(ini, "task", "1"));
    out->runkey    = AsBool(IniGet(ini, "runkey", "1"));
    out->service   = AsBool(IniGet(ini, "service", "0"));
    out->watchdog  = AsBool(IniGet(ini, "watchdog", "1"));
    out->expireAt  = _strtoi64(IniGet(ini, "expire", "0").c_str(), nullptr, 10);
    out->layer     = IniGet(ini, "layer");
    out->heals     = atoi(IniGet(ini, "heals", "0").c_str());
    out->healStart = _strtoi64(IniGet(ini, "heal_start", "0").c_str(), nullptr, 10);
    out->serverIps = IniGet(ini, "server_ips");
    return true;
}

bool SaveState(const PersistedState& s) {
    std::string ini;
    IniSet(ini, "active", s.active ? "1" : "0");
    IniSet(ini, "punish", s.punishId);
    IniSet(ini, "mode", s.mode);
    IniSet(ini, "note", s.note);
    IniSet(ini, "port", std::to_string(s.port));
    IniSet(ini, "wininet", Bool(s.wininet));
    IniSet(ini, "winhttp", Bool(s.winhttp));
    IniSet(ini, "env", Bool(s.env));
    IniSet(ini, "pac", Bool(s.pac));
    IniSet(ini, "divert", Bool(s.divert));
    IniSet(ini, "dns", Bool(s.dns));
    IniSet(ini, "task", Bool(s.task));
    IniSet(ini, "runkey", Bool(s.runkey));
    IniSet(ini, "service", Bool(s.service));
    IniSet(ini, "watchdog", Bool(s.watchdog));
    IniSet(ini, "expire", std::to_string(s.expireAt));
    IniSet(ini, "layer", s.layer);
    IniSet(ini, "heals", std::to_string(s.heals));
    IniSet(ini, "heal_start", std::to_string(s.healStart));
    IniSet(ini, "server_ips", s.serverIps);
    return WriteSealed(StatePath(), ini);
}

bool ClearState() {
    // 不删文件：保留一个 active=0 的空状态，避免"文件消失"本身成为痕迹。
    PersistedState empty;
    return SaveState(empty);
}

std::vector<QueuedAck> LoadAcks() {
    std::vector<QueuedAck> out;
    std::string ini;
    if (!ReadSealed(AckPath(), &ini)) return out;
    size_t pos = 0;
    while (pos < ini.size()) {
        size_t end = ini.find('\n', pos);
        if (end == std::string::npos) end = ini.size();
        std::string line = ini.substr(pos, end - pos);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.rfind("ack=", 0) == 0) {
            const std::string entry = line.substr(4);
            const size_t bar = entry.find('|');
            if (bar != std::string::npos) {
                out.push_back(QueuedAck{entry.substr(0, bar), entry.substr(bar + 1)});
            }
        }
        pos = end + 1;
    }
    return out;
}

bool SaveAcks(const std::vector<QueuedAck>& acks) {
    if (acks.empty()) {
        DeleteFileW(AckPath().c_str());
        return true;
    }
    std::string ini;
    for (const auto& a : acks) ini += "ack=" + a.punishId + "|" + a.detail + "\r\n";
    return WriteSealed(AckPath(), ini);
}

void QueueAck(const std::string& punishId, const std::string& detail) {
    if (punishId.empty()) return;
    auto acks = LoadAcks();
    for (auto& a : acks) {
        if (a.punishId == punishId) { a.detail = detail; SaveAcks(acks); return; }
    }
    acks.push_back(QueuedAck{punishId, detail});
    SaveAcks(acks);
}

}  // namespace bh
