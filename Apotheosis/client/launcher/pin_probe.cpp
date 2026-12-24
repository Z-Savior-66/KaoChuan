#include "Api.cpp"
#include "../../src/license/LicenseGate.cpp"
#include "../../../shared/pinnedtls/pinned_http.h"
#include <cstdio>
#include <string>
#include <vector>

namespace {

bool ReadAll(const char* path, std::string* out) {
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || !f) return false;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size > 0) {
        out->resize(static_cast<size_t>(size));
        const size_t got = fread(out->data(), 1, static_cast<size_t>(size), f);
        out->resize(got);
    }
    fclose(f);
    return true;
}

// 与运行时校验使用同一段哈希代码：避免"测试用的指纹"和"程序实际比对的值"不一致。
int Fingerprint(const char* path) {
    std::string raw;
    if (!ReadAll(path, &raw) || raw.empty()) return 2;
    std::string der;
    DWORD needed = 0;
    if (CryptStringToBinaryA(raw.data(), static_cast<DWORD>(raw.size()), CRYPT_STRING_BASE64HEADER,
                             nullptr, &needed, nullptr, nullptr) && needed > 0) {
        der.resize(needed);
        if (!CryptStringToBinaryA(raw.data(), static_cast<DWORD>(raw.size()), CRYPT_STRING_BASE64HEADER,
                                  reinterpret_cast<BYTE*>(der.data()), &needed, nullptr, nullptr)) {
            return 2;
        }
        der.resize(needed);
    } else {
        der = raw;   // 已经是 DER
    }
    const std::string hex = pinned_http::detail::Sha256Hex(der.data(), der.size());
    if (hex.empty()) return 2;
    printf("%s\n", hex.c_str());
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 3 && std::string(argv[1]) == "--fingerprint") {
        return Fingerprint(argv[2]);
    }
    if (argc != 4) return 2;
    const std::string server = argv[1], pin = argv[2];
    const bool shouldPass = std::string(argv[3]) == "ok";
    api::Config cfg;
    cfg.server = server;
    cfg.pin = pin;
    const auto first = api::HttpCall(cfg, L"POST", "/probe", "test-body", "test-session");
    license::g_cfg.server = server;
    license::g_cfg.pin = pin;
    std::string body, err;
    const bool second = license::HttpCall("POST", "/probe", "test-body", "test-session", &body, &err);
    const auto third = pinned_http::Call(server, "POST", "/probe", pin, "", "test-vendor", "test-token", "test-body");
    const auto download = pinned_http::Call(server, "GET", "/download", pin, "test-session", "", "", "");
    const std::string binary("\0\1\xff", 3);
    if (shouldPass) {
        return first.ok && first.body == "ok" && second && body == "ok" && third.ok && third.body == "ok" &&
                       download.ok && download.body == binary
                   ? 0
                   : 1;
    }
    return !first.ok && !second && !third.ok && !download.ok ? 0 : 1;
}
