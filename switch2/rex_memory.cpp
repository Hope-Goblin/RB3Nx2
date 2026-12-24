// SPDX-License-Identifier: GPL-2.0-only
#include "rex_memory.h"

namespace band3::nx2 {
namespace {
constexpr uint64_t raw=0x1'0000'0000ull;
constexpr uint64_t physical_size=0x2000'0000;
struct View {uint32_t start,end;uint64_t backing;};
constexpr View views[]={
    {0x00000000,0x3fffffff,0x00000000},
    {0x40000000,0x7effffff,0x40000000},
    {0x7f000000,0x7fffffff,raw},
    {0x80000000,0x8fffffff,0x80000000},
    {0x90000000,0x9fffffff,0x80000000},
    {0xa0000000,0xbfffffff,raw},
    {0xc0000000,0xdfffffff,raw},
    {0xe0000000,0xffffffff,raw+0x1000},
};
}

std::optional<uint64_t> MemoryWindows::Address(uint32_t address,size_t length,bool physical){
    if(!length)return {};
    if(physical){
        // ReXGlue Memory::TranslatePhysical strips the high three bits.
        uint64_t start=address&(physical_size-1);
        if(length>physical_size-start)return {};
        return raw+start;
    }
    for(auto& v:views)if(address>=v.start && address<=v.end){
        if(length>uint64_t(v.end)-address+1)return {};
        const auto start=v.backing+(address-v.start);
        if(start>=raw+physical_size || length>raw+physical_size-start)return {};
        return start;
    }
    return {};
}
bool MemoryWindows::Bind(std::optional<uint64_t> offset,Bytes data){
    if(!offset || !data.data() || count_==regions_.size())return false;
    for(size_t i=0;i<count_;++i){
        auto& r=regions_[i];
        if(*offset<r.start+r.data.size() && r.start<*offset+data.size())return false;
    }
    regions_[count_++]={*offset,data};
    return true;
}
MemoryWindows::Bytes MemoryWindows::Find(std::optional<uint64_t> offset,size_t length) const {
    if(offset)for(size_t i=0;i<count_;++i){
        auto& r=regions_[i];
        if(*offset>=r.start && *offset-r.start<r.data.size()){
            const auto at=size_t(*offset-r.start);
            if(length<=r.data.size()-at)return r.data.subspan(at,length);
        }
    }
    return {};
}
bool MemoryWindows::BindVirtual(uint32_t address,Bytes data){return Bind(Address(address,data.size(),false),data);}
bool MemoryWindows::BindPhysical(uint32_t address,Bytes data){return Bind(Address(address,data.size(),true),data);}
MemoryWindows::Bytes MemoryWindows::Virtual(uint32_t address,size_t length) const{return Find(Address(address,length,false),length);}
MemoryWindows::Bytes MemoryWindows::Physical(uint32_t address,size_t length) const{return Find(Address(address,length,true),length);}
} // namespace band3::nx2
