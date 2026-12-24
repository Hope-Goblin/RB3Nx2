// SPDX-License-Identifier: GPL-2.0-only
// ABI and layout follow ReXGlue 0.10.1 src/kernel/xboxkrnl/xboxkrnl_memory.cpp,
// Copyright 2022 Ben Vanik and Xenia contributors, modified by Tom Clay 2026.
// See ../vendor/rexglue/LICENSE. Replaces desktop heap operations with the
// private Switch 2 arena. No guest address is passed to a host OS mapping API.
#include "exports.h"
#include "../image/xex.h"
#include "../guest/heap.h"
#include <rex/ppc/context.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <new>

namespace band3::nx2::guestmem {
namespace {
using U=std::uint32_t;
using B=std::uint8_t;
constexpr U ok=0,invalid=0xc000000d,oom=0xc0000017,unallocated=0xc00000a0,small=0xc0000023;
constexpr U commit=0x1000,reserve=0x2000,decommit=0x4000,release=0x8000;
constexpr U topDown=0x100000,large=0x20000000,huge=0x80000000;
constexpr U page=4096,big=65536,unit=0x1000000,phys=0xa0000000;
// The first 512 MiB of the 64 KiB heap belongs to the independent CRT.
constexpr U normalLimit=kTitleHeapBase,largeBegin=kTitleHeapEnd,largeLimit=0x70000000,physicalLimit=0x1fd00000;
constexpr U Max(U a,U b){return a>b?a:b;}
constexpr U Min(U a,U b){return a<b?a:b;}
constexpr U up(U n,U align){
    return n>UINT32_MAX-(align-1)?0:(n+align-1)&~(align-1);
}
constexpr U down(U n,U align){return n&~(align-1);}
U read32(const B* p){U n;std::memcpy(&n,p,4);return std::byteswap(n);}
void write32(B* p,U n){n=std::byteswap(n);std::memcpy(p,&n,4);}
enum class Kind {Startup,Virtual,Physical,Pool};
// The map key is the canonical guest address. Lookups through mirrored
// views resolve to one record, so an alias can never allocate over a peer.
struct Region {U end,access;Kind kind;U handle;};
std::map<U,Region> regions;
std::mutex guard;
Arena* active{};
U canonical(U addr){
    const auto offset=Offset(addr);
    return offset>=kPhysicalBase?U(phys+offset-kPhysicalBase):U(offset);
}
auto locate(U key){
    auto i=regions.upper_bound(key);
    if(i!=regions.begin() && key<std::prev(i)->second.end)return std::prev(i);
    return regions.end();
}
// One bit per page of the physical window, set while a region covers it. The
// title allocates vertex buffers whenever a text label changes and keeps
// thousands of blocks, so walking the map from the top cost milliseconds.
constexpr U physicalPages=0x20000000/page;
std::array<uint64_t,physicalPages/64> usedPages{};
void mark(U first,U last,bool used){
    if(first<phys)return;
    for(U p=(first-phys)/page,e=(last-phys)/page;p<e;){
        const U bit=p&63,n=Min(64-bit,e-p);
        const uint64_t mask=(n==64?~uint64_t{}:(uint64_t{1}<<n)-1)<<bit;
        if(used)usedPages[p/64]|=mask;else usedPages[p/64]&=~mask;
        p+=n;
    }
}
// Highest page below p with the wanted state, plus one. Zero when none.
U below(U p,bool used){
    while(p){
        const U word=(p-1)/64,top=(p-1)&63;
        uint64_t bits=used?usedPages[word]:~usedPages[word];
        bits&=~uint64_t{}>>(63-top);
        if(bits)return word*64+64-U(std::countl_zero(bits));
        p=word*64;
    }
    return 0;
}
// Same answer as gap(...,true) below: the highest aligned fit.
U physicalGap(U lo,U hi,U bytes,U align){
    if(!bytes || hi<=lo || bytes>hi-lo || !std::has_single_bit(align))return 0;
    while(hi>=lo && bytes<=hi-lo){
        const U at=down(hi-bytes,align);
        if(at<lo)return 0;
        const U last=below((at+bytes-phys+page-1)/page,true);
        if(last<=(at-phys)/page)return at;
        hi=phys+below(last,false)*page;
    }
    return 0;
}
// Use half-open intervals so a request touching the next object is legal.
U gap(U lo,U hi,U bytes,U align,bool reverse){
    if(!bytes || hi<=lo || bytes>hi-lo || !std::has_single_bit(align))return 0;
    if(reverse){
        while(hi>=lo && bytes<=hi-lo){
            U at=down(hi-bytes,align);
            if(at<lo)return 0;
            auto next=regions.lower_bound(at+bytes);
            if(next==regions.begin())return at;
            auto prev=std::prev(next);
            if(prev->second.end<=at)return at;
            hi=prev->first;
        }
    }else{
        U at=up(lo,align);
        while(at && at<hi && bytes<=hi-at){
            auto next=regions.lower_bound(at+bytes);
            if(next==regions.begin())return at;
            auto prev=std::prev(next);
            if(prev->second.end<=at)return at;
            at=up(prev->second.end,align);
        }
    }
    return 0;
}
bool create(U at,U bytes,U access,Kind kind,U handle,bool touch){
    if(!at || !bytes || !ValidRange(at,bytes))return false;
    try{
        const auto [it,inserted]=regions.emplace(at,Region{at+bytes,access,kind,handle});
        if(!inserted)return false;
        if(touch && !active->Commit(at,bytes)){regions.erase(it);return false;}
        mark(at,at+bytes,true);
        return true;
    }catch(const std::bad_alloc&){return false;}
}
bool destroy(U addr,Kind kind){
    auto it=regions.find(canonical(addr));
    if(it==regions.end() || it->second.kind!=kind || it->second.handle!=addr)return false;
    if(!active->Decommit(it->first,it->second.end-it->first))return false;
    mark(it->first,it->second.end,false);
    regions.erase(it);
    return true;
}
U allocateVM(PPCContext& c){
    auto* address=active->Translate(c.r3.u32,4);
    auto* size=active->Translate(c.r4.u32,4);
    if(!address || !size || address==size)return invalid;
    U at=read32(address),bytes=read32(size),kind=c.r5.u32,access=c.r6.u32;
    if(!bytes || !(kind&(commit|reserve)) || (kind&0x80000u) || (access&0xf0u))return invalid;
    if(bytes&0x80000000u)bytes=0u-bytes;
    bool high=at?at>=normalLimit:(kind&large)!=0;
    U granule=high?big:page;
    U lo=high?largeBegin:big,hi=high?largeLimit:normalLimit;
    U aligned=down(at,granule);
    if(at && (aligned<lo || aligned>=hi || bytes>hi-at))return invalid;
    bytes=up(bytes+(at-aligned),at?granule:big);
    if(!bytes || bytes>hi-lo)return oom;
    bool touch=kind&commit;
    if(!at){
        aligned=gap(lo,hi,bytes,granule,kind&topDown);
    }else{
        if(bytes>hi-aligned)return invalid;
        auto it=locate(aligned);
        if(it!=regions.end()){
            if((kind&reserve) || it->second.kind!=Kind::Virtual ||
               aligned+bytes>it->second.end)return oom;
            if(!active->Commit(aligned,bytes))return oom;
            it->second.access=access;
            write32(address,aligned);write32(size,bytes);return ok;
        }
        if(!gap(aligned,aligned+bytes,bytes,granule,false))return oom;
    }
    if(!create(aligned,bytes,access,Kind::Virtual,aligned,touch))return oom;
    write32(address,aligned);write32(size,bytes);
    return ok;
}
U freeVM(PPCContext& c){
    auto* address=active->Translate(c.r3.u32,4);
    auto* size=active->Translate(c.r4.u32,4);
    if(!address || !size || address==size)return invalid;
    U at=read32(address),bytes=read32(size),kind=c.r5.u32;
    auto it=locate(at);
    if(!at || it==regions.end())return unallocated;
    if(it->second.kind!=Kind::Virtual)return invalid;
    U granule=at<normalLimit?page:big;
    if(kind==release){
        if(at!=it->first)return invalid;
        bytes=it->second.end-at;
    }else if(kind==decommit){
        if(!bytes || at%granule || bytes>it->second.end-at)return invalid;
        bytes=up(bytes,granule);
        if(!bytes || bytes>it->second.end-at)return invalid;
    }else return invalid;
    // Output arguments must remain addressable after the release.
    for(U arg:{c.r3.u32,c.r4.u32})if(arg<at+bytes && uint64_t(arg)+4>at)return invalid;
    if(!active->Decommit(at,bytes))return unallocated;
    if(kind==release)regions.erase(it);
    write32(address,at);write32(size,bytes);
    return ok;
}
U physical(PPCContext& c){
    U size=c.r4.u32,protect=c.r5.u32,lo=c.r6.u32,hi=c.r7.u32,alignment=c.r8.u32;
    if(!(protect&6) || lo>hi || lo>=physicalLimit)return 0;
    U granule=protect&large?big:protect&huge?unit:page;
    U length=up(size,granule);
    U stride=up(Max(alignment,granule),granule);
    if(!stride || !length || !std::has_single_bit(stride) || stride>physicalLimit)return 0;
    // Reserve the first 16 MiB for writeback and the SDK's upper guard.
    const auto key=physicalGap(phys+Max(lo,unit),phys+Min(hi,physicalLimit-1)+1,length,stride);
    if(!key)return 0;
    U handle=granule==big?key:granule==unit?key+0x20000000u:key+0x40000000u-page;
    return create(key,length,protect&0x607u,Kind::Physical,handle,true)?handle:0;
}
U pool(PPCContext& c){
    U length=up(c.r3.u32,page);
    if(!length)return 0;
    U key=gap(big,normalLimit,length,page,true);
    const bool little=c.r3.u32<=0xfd8u;
    U handle=key+(little?8:0);
    if(!create(key,length,4,Kind::Pool,handle,true))return 0;
    if(little){
        auto* header=active->Translate(key,8);
        header[2]=0xaa;
        write32(header+4,c.r4.u32);
    }
    return handle;
}
U queryVM(PPCContext& c){
    auto* dst=active->Translate(c.r4.u32,28);
    U address=c.r3.u32;
    if(!dst || c.r5.u32>2 || !ValidRange(address,1))return invalid;
    U at=canonical(address),first=down(at,page);
    U viewEnd=address<normalLimit?normalLimit:address<0x7f000000?0x7f000000:
              address<0x80000000?0x80000000:address<0x90000000?0x90000000:
              address<0xa0000000?0xa0000000:address<0xc0000000?0xc0000000:
              address<0xe0000000?0xe0000000:0xfffff000;
    U end=at+(viewEnd-address),base=0,protect=0,state=0x10000;
    auto it=locate(at);
    if(it!=regions.end()){
        base=address-(at-it->first);
        end=Min(end,it->second.end);
        protect=it->second.access;
        const bool present=active->Translate(first,page)!=nullptr;
        state=present?commit:reserve;
        if(it->second.kind==Kind::Virtual){
            U limit=first+page;
            while(limit<end && (active->Translate(limit,page)!=nullptr)==present)limit+=page;
            end=limit;
        }
    }else{
        auto next=regions.upper_bound(at);
        if(next!=regions.end())end=Min(end,next->first);
    }
    const std::array<U,7> info={down(address,page),base,protect,end-first,state,
                                state==commit?protect:0,0x20000};
    for(auto word:info){write32(dst,word);dst+=4;}
    return ok;
}
U stats(PPCContext& c){
    auto* dst=active->Translate(c.r3.u32,104);
    if(!dst)return invalid;
    if(read32(dst)!=104)return small;
    std::array<U,26> data{};
    data[0]=104;data[1]=kPhysicalBytes/page;data[25]=data[1]-1;
    data[4]=largeLimit-big-(largeBegin-normalLimit);
    for(const auto& [key,r]:regions){
        const auto count=(r.end-key)/page;
        if(key<largeLimit)data[5]+=r.end-key;
        if(r.kind==Kind::Physical)data[6]+=count;
        else if(r.kind==Kind::Pool)data[7]+=count;
        else if(r.kind==Kind::Virtual){
            for(U p=key;p<r.end;p+=page)if(active->Translate(p,page))++data[11];
        }else if(key>=phys)data[2]+=count;
        else if(key>=0x80000000)data[9]+=count;
        else if(key>=0x71000000 && key<0x71040000)data[8]+=count;
        else data[10]+=count;
    }
    const auto pages=U(active->CommittedBytes()/page);
    data[3]=data[1]-Min(data[1],pages);
    for(auto word:data){write32(dst,word);dst+=4;}
    return ok;
}

enum class Op {Alloc,Free,Query,Phys,FreePhys,ToPhys,Size,Protect,Stats,Pool,PoolFree};
template<Op op> void invoke(PPCContext& c,B* base){
    std::lock_guard lock(guard);
    if(!active || !base || active->Base()!=base){
        c.r3.u64=(op==Op::Alloc || op==Op::Free || op==Op::Query || op==Op::Stats)?invalid:0;
        return;
    }
    const auto at=c.r3.u32;
    if constexpr(op==Op::Alloc)c.r3.u64=allocateVM(c);
    if constexpr(op==Op::Free)c.r3.u64=freeVM(c);
    if constexpr(op==Op::Query)c.r3.u64=queryVM(c);
    if constexpr(op==Op::Stats)c.r3.u64=stats(c);
    if constexpr(op==Op::Phys)c.r3.u64=physical(c);
    if constexpr(op==Op::Pool)c.r3.u64=pool(c);
    if constexpr(op==Op::FreePhys)destroy(c.r4.u32,Kind::Physical);
    if constexpr(op==Op::PoolFree){
        auto it=locate(at);
        if(it!=regions.end() && it->second.kind==Kind::Pool && it->second.handle==at){
            U key=it->first;
            if(active->Decommit(key,it->second.end-key))regions.erase(it);
        }
    }
    if constexpr(op==Op::Size || op==Op::Protect || op==Op::ToPhys){
        U key=canonical(at);
        auto it=locate(key);
        c.r3.u64=0;
        if(!ValidRange(at,1) || it==regions.end())return;
        if constexpr(op==Op::Size)c.r3.u64=it->second.end-it->first;
        if constexpr(op==Op::Protect)c.r3.u64=active->Translate(at,1)?it->second.access:0;
        if constexpr(op==Op::ToPhys)if(key>=phys)c.r3.u64=key-phys;
    }
}
}

bool Bind(Arena& arena){
    std::lock_guard lock(guard);
    if(active || !arena.Base())return false;
    // Preserve startup commitments, including those from other host drivers.
    try{
        auto registerExisting=[&](U first,U limit){
            for(U p=first;p<limit;){
                if(!arena.Translate(p,page)){p+=page;continue;}
                U start=p;
                do{p+=page;}while(p<limit && arena.Translate(p,page));
                regions.emplace(start,Region{p,4,Kind::Startup,start});
                mark(start,p,true);
            }
        };
        registerExisting(big,0x7f000000);
        registerExisting(0x80000000,0x90000000);
        registerExisting(phys,0xc0000000);
    }catch(const std::bad_alloc&){regions.clear();usedPages={};return false;}
    active=&arena;
    return true;
}
B* ServiceBytes(B* base,U address,std::size_t length){
    if(!active || active->Base()!=base || !ValidRange(address,length))return nullptr;
    constexpr size_t start=image::kImageBase+image::kImageSize;
    constexpr size_t end=start+(image::kCodeSize+65536ull)*2;
    const auto offset=Offset(address);
    if(offset<end && offset+length>start)return nullptr;
    return active->Translate(address,length);
}
void Unbind(){
    std::lock_guard lock(guard);
    if(!active)return;
    for(const auto& [key,r]:regions)if(r.kind!=Kind::Startup)active->Decommit(key,r.end-key);
    active=nullptr;
    regions.clear();
    usedPages={};
}
} // namespace band3::nx2::guestmem

#define MEMORY_ENTRY(name,op) extern "C" REX_FUNC(__imp__##name){ \
    using namespace band3::nx2::guestmem; invoke<Op::op>(ctx,base); }
MEMORY_ENTRY(NtAllocateVirtualMemory,Alloc)
MEMORY_ENTRY(NtFreeVirtualMemory,Free)
MEMORY_ENTRY(NtQueryVirtualMemory,Query)
MEMORY_ENTRY(MmAllocatePhysicalMemoryEx,Phys)
MEMORY_ENTRY(MmFreePhysicalMemory,FreePhys)
MEMORY_ENTRY(MmQueryAllocationSize,Size)
MEMORY_ENTRY(MmQueryAddressProtect,Protect)
MEMORY_ENTRY(MmGetPhysicalAddress,ToPhys)
MEMORY_ENTRY(MmQueryStatistics,Stats)
MEMORY_ENTRY(ExAllocatePoolTypeWithTag,Pool)
MEMORY_ENTRY(ExAllocatePoolWithTag,Pool)
MEMORY_ENTRY(ExFreePool,PoolFree)
#undef MEMORY_ENTRY
