// SPDX-License-Identifier: GPL-2.0-only
#include "save_data.h"
#include "../startup_log.h"
#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#ifdef __SWITCH2__
#include <unistd.h>
#endif

namespace band3::nx2::saves {
namespace {
namespace fs=std::filesystem;
fs::path root;
bool ready=false;
uint32_t signedIn=0;
std::map<std::string,fs::path> mounts;
// Loader threads look up paths while the title mounts and unmounts.
std::recursive_mutex gate;
// The SDK's first profile, so a save folder can move between this port and
// the desktop version. Later pads differ in the low bits only and stay
// clear of the guest bits RB3 tests.
constexpr uint64_t firstXuid=0xB13EBABEBABEBABEull;

std::string lower(std::string_view text){
    std::string out(text);
    for(char& c:out)if(c>='A' && c<='Z')c+='a'-'A';
    return out;
}
std::string hex(uint64_t value,int digits){
    char text[17]{};
    std::snprintf(text,sizeof text,"%0*llX",digits,static_cast<unsigned long long>(value));
    return text;
}
uint32_t word(const uint8_t* p){uint32_t v;std::memcpy(&v,p,4);return std::byteswap(v);}
// Encode anything a FAT volume or a path parser could reinterpret.
std::string hostName(std::string_view text){
    std::string out;
    for(unsigned char c:text){
        const bool plain=(c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9') ||
                         c=='_' || c=='-' || (c=='.' && !out.empty());
        if(plain)out+=char(c);
        else out+='%'+hex(c,2);
    }
    if(out.ends_with('.')){out.pop_back();out+="%2E";}
    return out;
}
std::string packageName(const Record& data){
    const char* name=reinterpret_cast<const char*>(data.data()+0x108);
    return std::string(name,strnlen(name,42));
}
fs::path owner(uint32_t user){
    const auto profile=OnPad(user);
    return root/hex(profile?profile->xuid:0,16);
}
fs::path folder(uint32_t user,const Record& data){
    return owner(user)/hex(word(data.data()+4),8)/hostName(packageName(data));
}
fs::path header(const fs::path& package){return fs::path(package).concat(".header");}
bool makeFolder(const fs::path& path){
    std::error_code ec;
    fs::create_directories(path,ec);
    return fs::is_directory(path,ec) && !ec;
}
// Packages are flat. The console C library removes files and folders with
// separate calls, so fs::remove_all cannot finish there.
bool clearFolder(const fs::path& path){
    std::error_code ec;
    std::vector<fs::path> items;
    for(fs::directory_iterator it(path,ec),end;!ec && it!=end;it.increment(ec))items.push_back(it->path());
    if(ec)return false;
    for(const auto& item:items){fs::remove(item,ec);if(fs::exists(item,ec))return false;}
#ifdef __SWITCH2__
    rmdir(path.string().c_str());
#else
    fs::remove(path,ec);
#endif
    return true;
}
}

bool Store(const fs::path& path,const std::vector<uint8_t>& bytes){
    const auto pending=fs::path(path).concat(".new");
    auto* file=std::fopen(pending.string().c_str(),"wb");
    if(!file)return false;
    bool ok=bytes.empty() || std::fwrite(bytes.data(),1,bytes.size(),file)==bytes.size();
    ok=!std::fflush(file) && ok;
    ok=!std::fclose(file) && ok;
    std::error_code ec;
    if(!ok){fs::remove(pending,ec);return false;}
    // FAT cannot replace in one step. The complete new copy exists before
    // the old one goes, and Load accepts it if power is lost in between.
    fs::remove(path,ec);
    fs::rename(pending,path,ec);
    return !ec;
}
bool Load(const fs::path& path,std::vector<uint8_t>& bytes,size_t limit){
    std::error_code ec;
    auto source=path;
    if(!fs::is_regular_file(source,ec)){
        source=fs::path(path).concat(".new");
        if(!fs::is_regular_file(source,ec))return false;
    }
    const auto size=fs::file_size(source,ec);
    if(ec || size>limit)return false;
    auto* file=std::fopen(source.string().c_str(),"rb");
    if(!file)return false;
    bytes.resize(size_t(size));
    const bool ok=bytes.empty() || std::fread(bytes.data(),1,bytes.size(),file)==bytes.size();
    std::fclose(file);
    return ok;
}
bool Open(const fs::path& path,bool enabled){
    std::lock_guard lock(gate);
    Close();
    if(!enabled || path.empty())return false;
    root=path;
    if(!makeFolder(root) || !makeFolder(root/"deluxe"))return false;
    const auto probe=root/"write-test";
    if(!Store(probe,{1,2,3}))return false;
    std::vector<uint8_t> check;
    const bool same=Load(probe,check) && check==std::vector<uint8_t>{1,2,3};
    std::error_code ec;
    fs::remove(probe,ec);
    if(!same)return false;
    ready=true;
    signedIn=1;
    return true;
}
void Close(){
    std::lock_guard lock(gate);
    mounts.clear();
    ready=false;signedIn=0;
    root.clear();
}
bool Ready() noexcept {return ready;}
uint32_t SignedIn() noexcept {return signedIn;}
uint32_t SignIn(uint32_t pads){
    std::lock_guard lock(gate);
    if(!ready)return 0;
    const auto changed=pads & 15u & ~signedIn;
    signedIn|=changed;
    return changed;
}
std::optional<Profile> OnPad(uint32_t pad){
    std::lock_guard lock(gate);
    if(!ready || pad>=4 || !(signedIn>>pad&1))return std::nullopt;
    return Profile{firstXuid-pad,"Player "+std::to_string(pad+1)};
}
bool Exists(uint32_t user,const Record& data){
    std::lock_guard lock(gate);
    std::error_code ec;
    if(!ready || packageName(data).empty())return false;
    const auto path=folder(user,data);
    std::vector<uint8_t> bytes;
    return fs::is_directory(path,ec) && Load(header(path),bytes,recordBytes) && bytes.size()==recordBytes;
}
Result Delete(uint32_t user,const Record& data){
    std::lock_guard lock(gate);
    if(!ready)return Result::noDevice;
    if(packageName(data).empty())return Result::invalid;
    const auto path=folder(user,data);
    std::error_code ec;
    if(!Exists(user,data))return Result::missing;
    std::erase_if(mounts,[&](const auto& item){return item.second==path;});
    // The header goes first. Without it the package no longer exists, even
    // if power is lost before its files are gone.
    fs::remove(fs::path(header(path)).concat(".new"),ec);
    fs::remove(header(path),ec);
    if(fs::exists(header(path),ec))return Result::denied;
    return clearFolder(path)?Result::ok:Result::denied;
}
Mounted Mount(uint32_t user,std::string_view name,const Record& data,uint32_t flags){
    std::lock_guard lock(gate);
    if(!ready)return {Result::noDevice,0};
    if(name.empty() || name.size()>32 || name.find_first_of(":/\\")!=name.npos || packageName(data).empty())
        return {Result::invalid,0};
    const auto path=folder(user,data);
    const bool present=Exists(user,data);
    bool create=false;
    switch(flags&15u){
        case 1:if(present)return {Result::exists,0};create=true;break;
        case 2:create=true;break;
        case 3:if(!present)return {Result::missing,0};break;
        case 4:create=!present;break;
        case 5:if(!present)return {Result::missing,0};create=true;break;
        default:return {Result::invalid,0};
    }
    if(create){
        if(present && Delete(user,data)!=Result::ok)return {Result::denied,0};
        std::error_code ec;
        if(fs::is_directory(path,ec) && !clearFolder(path))return {Result::denied,0};
        if(!makeFolder(path) || !Store(header(path),{data.begin(),data.end()}))return {Result::denied,0};
    }
    mounts[lower(name)]=path;
    return {Result::ok,create?1u:2u};
}
Result Unmount(std::string_view name){
    std::lock_guard lock(gate);
    return mounts.erase(lower(name))?Result::ok:Result::missing;
}
std::vector<Record> List(uint32_t user,uint32_t type){
    std::lock_guard lock(gate);
    std::vector<Record> out;
    if(!ready)return out;
    auto scan=[&](const fs::path& owner){
        std::error_code ec;
        for(fs::directory_iterator it(owner/hex(type,8),ec),end;!ec && it!=end;it.increment(ec)){
            if(!it->is_directory(ec))continue;
            std::vector<uint8_t> bytes;
            if(!Load(header(it->path()),bytes,recordBytes) || bytes.size()!=recordBytes)continue;
            auto& record=out.emplace_back();
            std::copy(bytes.begin(),bytes.end(),record.begin());
            const uint32_t id=std::byteswap(device);
            std::memcpy(record.data(),&id,4);
        }
    };
    if(OnPad(user))scan(owner(user));
    scan(root/hex(0,16));
    return out;
}
Location Locate(std::string_view path){
    std::lock_guard lock(gate);
    const auto colon=path.find(':');
    if(colon==path.npos || colon<2)return {};
    const auto mount=mounts.find(lower(path.substr(0,colon)));
    if(mount==mounts.end())return {};
    path.remove_prefix(colon+1);
    while(path.starts_with('\\') || path.starts_with('/'))path.remove_prefix(1);
    if(path.empty())return {true,mount->second,true};
    if(path.find_first_of("/\\:")!=path.npos || path=="." || path=="..")return {true,{},false};
    return {true,mount->second/hostName(path),false};
}
fs::path DeluxeFile(std::string_view name){
    std::lock_guard lock(gate);
    return ready?root/"deluxe"/fs::path(std::string(name)):fs::path{};
}
}
