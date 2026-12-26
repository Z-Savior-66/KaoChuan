// 启动器网络层自检：登录 / 取版本 / 下载 / 遥测 / 模型密钥。
// 只在开发机跑，不进发布包。
#include <windows.h>

#include <cstdio>
#include <string>
#include <vector>

#include "Api.h"

int wmain(int argc, wchar_t** argv) {
    if (argc < 5) {
        wprintf(L"usage: api_test <server> <secret> <user> <pass>\n");
        return 2;
    }
    api::Config cfg;
    cfg.server = std::string(argv[1], argv[1] + wcslen(argv[1]));
    cfg.secret = std::string(argv[2], argv[2] + wcslen(argv[2]));
    cfg.hwid = api::ComputeHwid();
    cfg.buildId = "launcher-test";
    cfg.insecureTls = false;
    if (argc >= 6) cfg.pubkey = std::string(argv[5], argv[5] + wcslen(argv[5]));
    if (argc >= 7) { cfg.pin = std::string(argv[6], argv[6] + wcslen(argv[6])); cfg.insecureTls = false; }

    std::string session;
    std::vector<api::VersionItem> versions;
    std::string err;
    if (!api::Login(cfg, std::string(argv[3], argv[3] + wcslen(argv[3])),
                    std::string(argv[4], argv[4] + wcslen(argv[4])), &session, &versions, &err)) {
        printf("LOGIN FAILED: %s\n", err.c_str());
        return 1;
    }
    printf("LOGIN OK session=%s versions=%zu pubkey=%s\n", session.c_str(), versions.size(),
           cfg.pubkey.empty() ? "(hmac)" : "(p256)");
    for (const auto& v : versions) {
        printf("  version=%s channel=%s selectable=%d sha=%s\n", v.version.c_str(), v.channel.c_str(),
               (int)v.selectable, v.sha256.c_str());
    }

    if (!versions.empty() && versions[0].selectable) {
        api::VersionItem picked;
        std::string selErr;
        if (!api::SelectVersion(cfg, session, versions[0].version, &picked, &selErr)) {
            printf("SELECT FAILED: %s\n", selErr.c_str());
            return 1;
        }
        printf("SELECT OK version=%s sha=%s\n", picked.version.c_str(), picked.sha256.c_str());
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        const std::wstring dst = std::wstring(tmp) + L"apoth-e2e.exe";
        std::string dlErr;
        const bool ok = api::DownloadBuild(cfg, session, picked, dst, &dlErr,
                                           [](int pct, void*) { printf("  progress=%d%%\n", pct); }, nullptr);
        printf("DOWNLOAD %s %s\n", ok ? "OK" : "FAILED", dlErr.c_str());
        DeleteFileW(dst.c_str());
    }

    std::string telErr;
    const bool tel = api::ReportTelemetry(cfg, session, "debug_detected", 2,
                                          "{\"dbg\":\"1\",\"api\":\"IsDebuggerPresent\"}", &telErr);
    printf("TELEMETRY %s %s\n", tel ? "OK" : "FAILED", telErr.c_str());

    std::string key, keyErr;
    const bool mk = api::FetchModelKey(cfg, session, "m_none", &key, &keyErr);
    printf("MODELKEY %s %s\n", mk ? "OK" : "DENIED", keyErr.c_str());
    return 0;
}
