// Cross-check both Windows verifiers against a response signed by Go.
#define APOTH_K1 "test-secret"
#define APOTH_RESP_PUB "test-public-key"
#include "Api.cpp"
#include "../../src/license/LicenseGate.cpp"
#include <fstream>
#include <iostream>
int main(int argc, char** argv) {
    if (argc != 2) return 2;
    std::ifstream f(argv[1]); std::string pub, response;
    std::getline(f, pub); std::getline(f, response);
    api::g_pubkey = pub; license::g_cfg.pubkey = pub;
    std::string out, err;
    auto check = [&](const std::string& input, bool expected) {
        const bool launcher = api::OpenEnvelope("test", input, &out, &err);
        const bool gate = license::OpenEnvelope(input, &out);
        return launcher == expected && gate == expected;
    };
    if (!check(response, true)) { std::cerr << "valid response rejected\n"; return 1; }
    auto bad = response;
    auto p = bad.find("\"ok\":true"); if (p == std::string::npos) return 2;
    bad.replace(p, 9, "\"ok\":null");
    if (!check(bad, false)) { std::cerr << "body tampering accepted\n"; return 1; }
    bad = response; p = bad.find("\"ts\":"); if (p == std::string::npos) return 2;
    p += 5; bad[p] = bad[p] == '1' ? '2' : '1';
    if (!check(bad, false)) { std::cerr << "timestamp tampering accepted\n"; return 1; }
    bad = response; p = bad.find("\"sig2\":\""); if (p == std::string::npos) return 2;
    p += 8; auto end = bad.find('"', p); bad.erase(p, end - p);
    if (!check(bad, false)) { std::cerr << "unsigned response accepted\n"; return 1; }
    api::Config pinned;
    pinned.server = "https://127.0.0.1:1"; pinned.pin = std::string(64, 'a');
    const auto request = api::HttpCall(pinned, L"POST", "/", "sensitive", "session");
    // 失败必须封闭：既不能成功，也不能静默回退成"无校验但成功"。
    if (request.ok || request.error.empty()) { std::cerr << "pinned request did not fail closed\n"; return 1; }
    license::g_cfg.server = pinned.server; license::g_cfg.pin = pinned.pin;
    std::string responseBody, requestError;
    if (license::HttpCall("POST", "/", "sensitive", "session", &responseBody, &requestError) || requestError.empty()) {
        std::cerr << "gate pin did not fail closed\n"; return 1;
    }
    HANDLE reader = nullptr, writer = nullptr;
    if (!CreatePipe(&reader, &writer, nullptr, 0)) return 2;
    const std::string token = "s_" + std::string(64, 'a');
    DWORD written = 0;
    if (!WriteFile(writer, token.data(), static_cast<DWORD>(token.size()), &written, nullptr)) return 2;
    CloseHandle(writer);
    std::string handle = std::to_string(reinterpret_cast<uintptr_t>(reader));
    char name[] = "test"; char flag[] = "--session-handle";
    char* args[] = {name, flag, handle.data()};
    if (!license::AdoptSessionFromCommandLine(3, args) || license::SessionId() != token) {
        std::cerr << "session pipe failed\n"; return 1;
    }
    wchar_t temp[MAX_PATH] = {};
    if (!GetTempPathW(MAX_PATH, temp)) return 2;
    const std::filesystem::path root = std::filesystem::path(temp) / (L"apoth-cache-test-" + api::Widen(api::RandomHex(8)));
    const auto cache = root / L"models" / L"decrypted";
    std::filesystem::create_directories(cache);
    for (const auto* name : {L"model.ONNX", L"model.engine", L"model.keyexp", L"keep.txt"}) {
        std::ofstream(cache / name) << "test";
    }
    const bool cleaned = license::CleanLegacyModelCacheAt(root.wstring());
    const bool good = cleaned && !std::filesystem::exists(cache / L"model.ONNX") &&
        !std::filesystem::exists(cache / L"model.engine") && !std::filesystem::exists(cache / L"model.keyexp") &&
        std::filesystem::exists(cache / L"keep.txt");
    std::filesystem::remove(cache / L"keep.txt"); std::filesystem::remove(cache);
    std::filesystem::remove(root / L"models"); std::filesystem::remove(root);
    if (!good) { std::cerr << "legacy cache cleanup failed\n"; return 1; }
    std::cout << "response verifier checks passed\n";
    return 0;
}
