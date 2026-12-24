#include "SavedLogin.h"
#include <windows.h>
#include <wincred.h>
#include <cstring>
#include <vector>

namespace saved_login {
bool Load(const std::wstring& target, Entry* out) {
    if (!out) return false;
    PCREDENTIALW credential = nullptr;
    if (!CredReadW(target.c_str(), CRED_TYPE_GENERIC, 0, &credential)) return false;
    bool ok = credential->UserName && credential->UserName[0] && credential->CredentialBlob &&
        credential->CredentialBlobSize >= sizeof(wchar_t) && credential->CredentialBlobSize % sizeof(wchar_t) == 0 &&
        credential->CredentialBlobSize <= CRED_MAX_CREDENTIAL_BLOB_SIZE;
    if (ok) {
        std::wstring data(credential->CredentialBlobSize / sizeof(wchar_t), L'\0');
        memcpy(data.data(), credential->CredentialBlob, credential->CredentialBlobSize);
        ok = data.size() > 1 && (data[0] == L'0' || data[0] == L'1') && data.find(L'\0') == std::wstring::npos;
        if (ok) { out->username = credential->UserName; out->automatic = data[0] == L'1'; out->password = data.substr(1); }
        SecureZeroMemory(data.data(), data.size() * sizeof(wchar_t));
    }
    if (credential->CredentialBlob) SecureZeroMemory(credential->CredentialBlob, credential->CredentialBlobSize);
    CredFree(credential);
    return ok;
}
bool Save(const std::wstring& target, const Entry& entry) {
    if (target.empty() || entry.username.empty() || entry.password.empty()) return false;
    std::wstring data(1, entry.automatic ? L'1' : L'0'); data += entry.password;
    if (data.size() * sizeof(wchar_t) > CRED_MAX_CREDENTIAL_BLOB_SIZE) { SecureZeroMemory(data.data(), data.size()*sizeof(wchar_t)); return false; }
    CREDENTIALW credential{};
    credential.Type = CRED_TYPE_GENERIC;
    credential.TargetName = const_cast<LPWSTR>(target.c_str());
    credential.UserName = const_cast<LPWSTR>(entry.username.c_str());
    credential.CredentialBlob = reinterpret_cast<LPBYTE>(data.data());
    credential.CredentialBlobSize = static_cast<DWORD>(data.size()*sizeof(wchar_t));
    credential.Persist = CRED_PERSIST_LOCAL_MACHINE;
    const bool ok = CredWriteW(&credential, 0) != FALSE;
    SecureZeroMemory(data.data(), data.size()*sizeof(wchar_t));
    return ok;
}
bool Clear(const std::wstring& target) {
    if (CredDeleteW(target.c_str(), CRED_TYPE_GENERIC, 0)) return true;
    return GetLastError() == ERROR_NOT_FOUND;
}
}
