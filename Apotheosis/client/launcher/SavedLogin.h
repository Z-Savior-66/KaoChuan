#pragma once
#include <string>
namespace saved_login {
struct Entry { std::wstring username; std::wstring password; bool automatic = false; };
bool Load(const std::wstring& target, Entry* out);
bool Save(const std::wstring& target, const Entry& entry);
bool Clear(const std::wstring& target);
}
