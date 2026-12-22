#include "upgrade.hpp"
#include <iostream>
using namespace echo::upgrade;
int main(){
    if(!(parse("v0.10.0")>parse("v0.9.9"))||parse("v1.0.0")<=parse("v0.99.1"))return 1;
    for(auto s:{"v1.2","v1.0.0.exe","v0.0.-1","../x","v01.2.3","v2.3.4/../"}){
        try{parse(s);return 2;}catch(std::runtime_error const&){}
    }
    Bytes old{1,2,3},fresh{'a','b','c'};
    auto hash=digest(fresh);
    if(hash!="ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")return 3;
    auto dir=fs::temp_directory_path()/("echo-check-"+std::to_string(GetCurrentProcessId())+"-"+std::to_string(GetTickCount64()));
    if(!fs::create_directory(dir))return 4;
    auto file=dir/"okad8m.gdecho.geode";
    std::ofstream(file,std::ios::binary).write("\1\2\3",3);
    try{replacePackage(file,old,fresh,digest(old));return 5;}catch(std::runtime_error const&){}
    if(readPackage(file)!=old)return 6;
    try{replacePackage(file,fresh,fresh,hash);return 7;}catch(std::runtime_error const&){}
    replacePackage(file,old,fresh,hash);
    if(readPackage(file)!=fresh)return 8;
    int backups=0;
    for(auto const& e:fs::directory_iterator(dir)){
        if(e.path().extension()==".bak"&&readPackage(e.path())==old){++backups;fs::remove(e.path());}
    }
    fs::remove(file);fs::remove(dir);
    if(backups!=1)return 9;
    std::puts("Echo update checks passed: versions, checksum, stale file, backup and replacement");
}
