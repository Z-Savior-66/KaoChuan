// 闸门自检：模拟主程序启动时做的事（读 license.ini + 心跳复核）。
// 用法： gate_test.exe --session s_xxx
#include <windows.h>

#include <cstdio>
#include <string>

#include "license/LicenseGate.h"

int main(int argc, char** argv) {
    if (!license::AdoptSessionFromCommandLine(argc, argv)) {
        printf("AdoptSession: FAILED\n");
        return 1;
    }
    printf("session: %s\n", license::SessionId().c_str());
    const bool ok = license::VerifySession();
    printf("VerifySession: %s\n", ok ? "PASS" : "FAILED");
    printf("ResolveModelPath(sunxds.engine): %s\n",
           license::ResolveModelPath("sunxds.engine").c_str());
    return ok ? 0 : 2;
}
