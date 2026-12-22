#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <algorithm>
#include <array>
#include <charconv>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <vector>
#include <stdexcept>
#pragma comment(lib,"bcrypt.lib")

namespace echo::upgrade {
namespace fs=std::filesystem;
using Bytes=std::vector<unsigned char>;
using Version=std::array<int,3>;
constexpr size_t limit=16u*1024u*1024u;
inline Version parse(std::string_view v){
    Version result{};
    if(!v.starts_with("v"))throw std::runtime_error("Missing version");
    v.remove_prefix(1);
    for(int i=0;i<3;++i){
        auto end=v.find('.');
        auto part=v.substr(0,end);
        if(part.empty()||part.size()>5||(part.size()>1&&part.front()=='0')||
           !std::all_of(part.begin(),part.end(),[](char c){return c>='0'&&c<='9';})||
           (i==2)!=(end==v.npos))throw std::runtime_error("Bad version");
        std::from_chars(part.data(),part.data()+part.size(),result[i]);
        if(i<2)v.remove_prefix(end+1);
    }
    return result;
}
inline bool validHash(std::string_view hash){
    return hash.size()==64&&hash.find_first_not_of("0123456789abcdef")==hash.npos;
}
inline std::string digest(Bytes const& b){
    BCRYPT_ALG_HANDLE alg{};
    if(BCryptOpenAlgorithmProvider(&alg,BCRYPT_SHA256_ALGORITHM,nullptr,0)<0)
        throw std::runtime_error("SHA-256 unavailable");
    unsigned char sum[32]{};
    auto rc=BCryptHash(alg,nullptr,0,const_cast<PUCHAR>(b.data()),static_cast<ULONG>(b.size()),sum,32);
    BCryptCloseAlgorithmProvider(alg,0);
    if(rc<0)throw std::runtime_error("Hash failed");
    std::string hex;
    for(auto c:sum){
        hex+="0123456789abcdef"[c>>4];
        hex+="0123456789abcdef"[c&15];
    }
    return hex;
}
inline Bytes readPackage(fs::path const& p){
    auto n=fs::file_size(p);
    if(!n||n>limit)throw std::runtime_error("Invalid package size");
    Bytes bytes(static_cast<size_t>(n));
    std::ifstream f(p,std::ios::binary);
    if(!f.read(reinterpret_cast<char*>(bytes.data()),bytes.size()))throw std::runtime_error("Read failed");
    return bytes;
}
// All paths stay beside the installed package. Never derive them from the server.
inline void replacePackage(fs::path const& target,Bytes const& oldBytes,Bytes const& data,std::string const& hash){
    auto attrs=GetFileAttributesW(target.c_str());
    if(target.filename()!=L"okad8m.gdecho.geode"||attrs==INVALID_FILE_ATTRIBUTES||
       (attrs&FILE_ATTRIBUTE_REPARSE_POINT)||data.empty()||data.size()>limit||
       !validHash(hash)||digest(data)!=hash||readPackage(target)!=oldBytes)
        throw std::runtime_error("Package changed or invalid");
    auto stem=target.wstring()+L"."+std::to_wstring(GetCurrentProcessId())+L"."+std::to_wstring(GetTickCount64());
    fs::path tmp=stem+L".tmp",bak=stem+L".bak";
    HANDLE h=CreateFileW(tmp.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE)throw std::runtime_error("Cannot stage update");
    DWORD n=0;
    bool written=WriteFile(h,data.data(),static_cast<DWORD>(data.size()),&n,nullptr)&&n==data.size()&&FlushFileBuffers(h);
    CloseHandle(h);
    try{
        if(!written||readPackage(tmp)!=data)throw std::runtime_error("Staging failed");
        if(!CopyFileW(target.c_str(),bak.c_str(),TRUE)||readPackage(bak)!=oldBytes)
            throw std::runtime_error("Backup failed");
        if(readPackage(target)!=oldBytes||!MoveFileExW(tmp.c_str(),target.c_str(),MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH))
            throw std::runtime_error("File in use");
    }catch(...){DeleteFileW(tmp.c_str());throw;}
    try{
        if(readPackage(target)!=data)throw std::runtime_error("Install verification failed");
    }catch(...){
        if(!CopyFileW(bak.c_str(),target.c_str(),FALSE))throw std::runtime_error("Restore the .bak in geode/mods");
        throw;
    }
}
}
