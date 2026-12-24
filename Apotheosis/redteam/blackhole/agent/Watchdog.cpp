#include "Watchdog.h"

#include <windows.h>

#include "Common.h"

namespace bh {

void Watchdog::Run(const EnsureFn& ensure, const std::atomic<bool>& stop) {
    HKEY key = nullptr;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    const bool watching =
        RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings",
                      0, KEY_NOTIFY, &key) == ERROR_SUCCESS;
    auto arm = [&]() {
        if (watching) {
            RegNotifyChangeKeyValue(key, TRUE, REG_NOTIFY_CHANGE_LAST_SET, event, TRUE);
        }
    };
    arm();

    ULONGLONG lastEnsure = 0;
    while (!stop.load()) {
        const DWORD wait = watching ? WaitForSingleObject(event, 1000) : (Sleep(1000), WAIT_TIMEOUT);
        const ULONGLONG nowTick = GetTickCount64();
        // 事件触发（代理被改）或每 5 秒例行复核
        if (wait == WAIT_OBJECT_0 || nowTick - lastEnsure > 5000) {
            if (wait == WAIT_OBJECT_0) {
                Log("watchdog: internet settings changed, re-applying");
                arm();
            }
            ensure();
            lastEnsure = nowTick;
        }
    }
    if (watching) RegCloseKey(key);
    if (event) CloseHandle(event);
}

}  // namespace bh
