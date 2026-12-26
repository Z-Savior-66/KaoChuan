#pragma once

#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace api {

struct VersionItem {    std::string version;
    std::string channel;
    std::string sha256;
    std::string download;
    std::string notes;
    std::string reason;
    long long size = 0;
    bool selectable = false;
    bool forced = false;
};

struct Config {
    std::string server = "https://43.142.96.150:8443";
    std::string secret;      // k1，用于信封 HMAC
    std::string k3;          // P10 指令专用密钥（释放 agent 时用）
    std::string pubkey;      // 响应验签公钥（ECDSA P-256，65B hex，公开无妨）
    std::string pin;         // 服务端证书指纹（sha256(cert DER)，hex）；填了就只认这一张
    std::string hwid;        // 机器码，首次运行生成
    std::string buildId;     // 本启动器版本
    bool insecureTls = false;
};

bool LoadConfig(Config* cfg, const std::wstring& path, std::string* error);
bool SaveConfig(const Config& cfg, const std::wstring& path);
std::string ComputeHwid();

// 登录：成功返回会话 id 与可用版本列表
bool Login(const Config& cfg, const std::string& user, const std::string& pass,
           std::string* session, std::vector<VersionItem>* versions, std::string* error);

bool SelectVersion(const Config& cfg, const std::string& session, const std::string& version,
                   VersionItem* picked, std::string* error);

struct DownloadProgress {
    int percent = 0;
    unsigned long long downloaded = 0;
    unsigned long long total = 0;
    double bytesPerSec = 0.0;
    int attempt = 1;
    bool verifying = false;
};

// 下载并校验 sha256；返回 false 时 error 带原因
bool DownloadBuild(const Config& cfg, const std::string& session, const VersionItem& item,
                   const std::wstring& dst, std::string* error,
                   void (*progress)(int percent, void* ctx), void* ctx);

bool DownloadBuildEx(const Config& cfg, const std::string& session, const VersionItem& item,
                     const std::wstring& dst, std::string* error,
                     void (*progress)(const DownloadProgress& p, void* ctx), void* ctx);

// 遥测上报（事件 + 特征位）
bool ReportTelemetry(const Config& cfg, const std::string& session, const std::string& event,
                     int severity, const std::string& bitsJson, std::string* error);

// 模型：取密钥并解密到缓存目录
bool FetchModelKey(const Config& cfg, const std::string& session, const std::string& modelId,
                   std::string* wrappedKey, std::string* err);
bool FetchModelBlob(const Config& cfg, const std::string& session, const std::string& modelId,
                    const std::wstring& dst, std::string* err);

struct ModelItem {
    std::string id;
    std::string name;
    std::string version;
    bool entitled = false;
};

// 拉取模型清单（含授权状态）
bool FetchModels(const Config& cfg, const std::string& session, std::vector<ModelItem>* out,
                 std::string* error);

}  // namespace api
