#pragma once
#include <windows.h>
#include <wincrypt.h>
#pragma comment(lib,"crypt32.lib")
#include <map>
#include <string>
#include <vector>
namespace modeltool_settings {
using Values=std::map<std::wstring,std::wstring>;
inline std::wstring protectToken(const std::wstring& value){
    if(value.empty())return {};
    DATA_BLOB input{DWORD(value.size()*sizeof(wchar_t)),reinterpret_cast<BYTE*>(const_cast<wchar_t*>(value.data()))},output{};
    if(!CryptProtectData(&input,L"Apotheosis model tool Token",nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&output))return {};
    constexpr wchar_t hex[]=L"0123456789abcdef";std::wstring result=L"DPAPI1:";result.reserve(7+output.cbData*2);
    for(DWORD i=0;i<output.cbData;++i){result+=hex[output.pbData[i]>>4];result+=hex[output.pbData[i]&15];}
    SecureZeroMemory(output.pbData,output.cbData);LocalFree(output.pbData);return result;
}
inline std::wstring unprotectToken(const std::wstring& value){
    if(value.rfind(L"DPAPI1:",0)!=0||(value.size()-7)%2!=0)return {};
    std::vector<BYTE> bytes((value.size()-7)/2);auto digit=[](wchar_t c){return c>=L'0'&&c<=L'9'?int(c-L'0'):c>=L'a'&&c<=L'f'?int(c-L'a'+10):-1;};
    for(size_t i=0;i<bytes.size();++i){const int a=digit(value[7+i*2]),b=digit(value[8+i*2]);if(a<0||b<0)return {};bytes[i]=BYTE(a*16+b);}
    DATA_BLOB input{DWORD(bytes.size()),bytes.data()},output{};
    if(!CryptUnprotectData(&input,nullptr,nullptr,nullptr,nullptr,CRYPTPROTECT_UI_FORBIDDEN,&output))return {};
    std::wstring result;if(output.cbData%sizeof(wchar_t)==0)result.assign(reinterpret_cast<wchar_t*>(output.pbData),output.cbData/sizeof(wchar_t));
    SecureZeroMemory(output.pbData,output.cbData);LocalFree(output.pbData);return result;
}
inline bool save(const std::wstring& path,const Values& values){
    HANDLE file=CreateFileW(path.c_str(),GENERIC_READ|GENERIC_WRITE,FILE_SHARE_READ,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(file==INVALID_HANDLE_VALUE)return false;
    LARGE_INTEGER size{};bool ok=GetFileSizeEx(file,&size)!=FALSE;
    if(ok&&size.QuadPart==0){const unsigned short bom=0xfeff;DWORD written=0;ok=WriteFile(file,&bom,sizeof(bom),&written,nullptr)&&written==sizeof(bom);}
    CloseHandle(file);if(!ok)return false;
    for(const auto& [key,value]:values){
        if(key==L"token"){
            const auto protectedValue=protectToken(value);if(!value.empty()&&protectedValue.empty())return false;
            if(!WritePrivateProfileStringW(L"settings",L"token_dpapi",protectedValue.c_str(),path.c_str()))return false;
            if(!WritePrivateProfileStringW(L"settings",L"token",nullptr,path.c_str()))return false;
        }else if(!WritePrivateProfileStringW(L"settings",key.c_str(),value.c_str(),path.c_str()))return false;
    }
    // Each key write is checked separately. A zero optional cache-flush result
    // does not describe the success of the preceding writes.
    WritePrivateProfileStringW(nullptr,nullptr,nullptr,path.c_str());
    return true;
}
inline Values load(const std::wstring& path,const std::vector<std::wstring>& keys){
    Values result;std::vector<wchar_t> value(32768);
    for(const auto& key:keys){const DWORD length=GetPrivateProfileStringW(L"settings",key.c_str(),L"",value.data(),DWORD(value.size()),path.c_str());
        if(key==L"token"){
            const DWORD protectedLength=GetPrivateProfileStringW(L"settings",L"token_dpapi",L"",value.data(),DWORD(value.size()),path.c_str());
            if(protectedLength>0&&protectedLength<value.size()-1){const auto token=unprotectToken(std::wstring(value.data(),protectedLength));if(!token.empty())result[key]=token;}
            else if(length>0&&length<value.size()-1){GetPrivateProfileStringW(L"settings",key.c_str(),L"",value.data(),DWORD(value.size()),path.c_str());result[key]=std::wstring(value.data(),length);}
        }else if(length>0&&length<value.size()-1)result[key]=std::wstring(value.data(),length);
    }
    return result;
}
}
