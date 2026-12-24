#pragma once
#include <windows.h>
#include <wincrypt.h>
#ifdef near
#undef near
#endif
#ifdef far
#undef far
#endif
#include <atomic>
#include <algorithm>
#include <cstdint>
#include <iterator>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>
#pragma comment(lib,"crypt32.lib")
namespace protected_engine_cache {
inline constexpr unsigned char magic[]{'A','P','E','C',1,0,0,0};
inline bool load(const std::filesystem::path& path,const std::string& fingerprint,std::vector<unsigned char>& result,std::string& error){
    try{
        std::ifstream stream(path,std::ios::binary|std::ios::ate);if(!stream){error="cache_missing";return false;}
        const auto size=stream.tellg();if(size<=sizeof(magic)||uint64_t(size)>2147483647ull){error="cache_size";return false;}
        std::vector<unsigned char> bytes(size_t(size),0);stream.seekg(0);stream.read(reinterpret_cast<char*>(bytes.data()),bytes.size());
        if(!stream||!std::equal(std::begin(magic),std::end(magic),bytes.begin())){error="cache_format";return false;}
        DATA_BLOB encrypted{DWORD(bytes.size()-sizeof(magic)),bytes.data()+sizeof(magic)};
        DATA_BLOB entropy{DWORD(fingerprint.size()),reinterpret_cast<BYTE*>(const_cast<char*>(fingerprint.data()))},plaintext{};
        if(!CryptUnprotectData(&encrypted,nullptr,&entropy,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&plaintext)){error="cache_integrity_or_account";return false;}
        try{std::vector<unsigned char> decoded(plaintext.pbData,plaintext.pbData+plaintext.cbData);SecureZeroMemory(plaintext.pbData,plaintext.cbData);LocalFree(plaintext.pbData);result=std::move(decoded);}
        catch(...){SecureZeroMemory(plaintext.pbData,plaintext.cbData);LocalFree(plaintext.pbData);throw;}
        error.clear();return !result.empty();
    }catch(...){error="cache_read_failed";return false;}
}
inline bool save(const std::filesystem::path& path,const std::string& fingerprint,std::span<const unsigned char> bytes,std::string& error){
    if(bytes.empty()||bytes.size()>2147483647ull||fingerprint.empty()){error="cache_input";return false;}
    DATA_BLOB input{DWORD(bytes.size()),const_cast<BYTE*>(bytes.data())};
    DATA_BLOB entropy{DWORD(fingerprint.size()),reinterpret_cast<BYTE*>(const_cast<char*>(fingerprint.data()))},encrypted{};
    if(!CryptProtectData(&input,L"Apotheosis engine cache",&entropy,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&encrypted)){error="cache_protect_failed";return false;}
    static std::atomic<uint64_t> serial{0};auto temporary=path;temporary+=L".tmp."+std::to_wstring(GetCurrentProcessId())+L"."+std::to_wstring(++serial);
    bool ok=false;
    try{
        std::ofstream stream(temporary,std::ios::binary|std::ios::trunc);
        if(stream){stream.write(reinterpret_cast<const char*>(magic),sizeof(magic));stream.write(reinterpret_cast<const char*>(encrypted.pbData),encrypted.cbData);stream.flush();ok=bool(stream);}
        stream.close();if(ok)ok=MoveFileExW(temporary.c_str(),path.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)!=FALSE;
    }catch(...){ok=false;}
    LocalFree(encrypted.pbData);
    if(!ok){std::error_code ec;std::filesystem::remove(temporary,ec);error="cache_write_failed";}else error.clear();
    return ok;
}
}
