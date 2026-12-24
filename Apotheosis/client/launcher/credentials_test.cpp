#include "SavedLogin.h"
#include <windows.h>
#include <string>
#include <cstdio>
int main() {
    const std::wstring target = L"Apotheosis/test/" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    saved_login::Entry in{L"test-user", L"test-password-123", true}, out;
    bool ok = saved_login::Save(target, in) && saved_login::Load(target, &out) &&
              out.username == in.username && out.password == in.password && out.automatic;
    out.automatic = false;
    ok = ok && saved_login::Save(target, out);
    saved_login::Entry again;
    ok = ok && saved_login::Load(target, &again) && !again.automatic && again.password == in.password;
    ok = saved_login::Clear(target) && ok;
    saved_login::Entry absent;
    ok = ok && !saved_login::Load(target, &absent);
    if (!out.password.empty()) SecureZeroMemory(out.password.data(), out.password.size()*sizeof(wchar_t));
    if (!again.password.empty()) SecureZeroMemory(again.password.data(), again.password.size()*sizeof(wchar_t));
    std::printf("credential storage: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
