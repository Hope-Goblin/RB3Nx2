// SPDX-License-Identifier: BSD-3-Clause
// ReXGlue v0.10.1, src/kernel/crt/{memory,string}.cpp.
// See ../vendor/rexglue/LICENSE. Keep only byte-oriented operations here.
// Omit the wide-string routines: these need target-endian handling before use.
// Use folded address checks for CRT byte operations and per-thread strtok state.
/**
 * @file        kernel/crt/memory.cpp
 *
 * @brief       Native memory operation hooks -- replaces recompiled PPC
 *              implementations of memcpy, memmove, memset, etc.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 * @license     BSD 3-Clause License
 */
#include <cstring>

#include <rex/ppc/context.h>

// NX2 maps several guest address ranges to the same physical bytes. Translate
// before calling libc and preserve the original alias in every pointer result.
#include "../guestmem/exports.h"
#include <stdexcept>
namespace {
using U=uint32_t;
uint8_t* bytes(uint8_t* base,U address,U count){
    auto* result=band3::nx2::guestmem::ServiceBytes(base,address,count);
    if(!result)throw std::runtime_error("Unmapped memory passed to the title CRT");
    return result;
}
void copyBytes(PPCContext& ctx,uint8_t* base,bool bounded){
    const U destination=ctx.r3.u32;
    const U source=bounded?ctx.r5.u32:ctx.r4.u32;
    const U count=bounded?ctx.r6.u32:ctx.r5.u32;
    if(bounded && (!destination || !source || count>ctx.r4.u32)){
        ctx.r3.u64=22;
        return;
    }
    // Two distinct Xbox addresses may refer to overlapping physical bytes.
    if(count)std::memmove(bytes(base,destination,count),bytes(base,source,count),count);
    ctx.r3.u64=bounded?0:destination;
}
void fillBytes(PPCContext& ctx,uint8_t* base){
    const U destination=ctx.r3.u32,count=ctx.r5.u32;
    if(count)std::memset(bytes(base,destination,count),ctx.r4.u8,count);
    ctx.r3.u64=destination;
}
}
REX_EXTERN(rexcrt_memcpy){copyBytes(ctx,base,false);}
REX_EXTERN(rexcrt_memmove){copyBytes(ctx,base,false);}
REX_EXTERN(rexcrt_XMemCpy){copyBytes(ctx,base,false);}
REX_EXTERN(rexcrt_memcpy_s){copyBytes(ctx,base,true);}
REX_EXTERN(rexcrt_memmove_s){copyBytes(ctx,base,true);}
REX_EXTERN(rexcrt_memset){fillBytes(ctx,base);}
REX_EXTERN(rexcrt_XMemSet){fillBytes(ctx,base);}
REX_EXTERN(rexcrt_XMemSet128){fillBytes(ctx,base);}
REX_EXTERN(rexcrt_memset_vmx){fillBytes(ctx,base);}
REX_EXTERN(rexcrt_memchr){
    const U address=ctx.r3.u32,count=ctx.r5.u32;
    ctx.r3.u64=0;
    if(!count)return;
    auto* start=bytes(base,address,count);
    auto* found=static_cast<uint8_t*>(std::memchr(start,ctx.r4.u8,count));
    if(found)ctx.r3.u64=address+U(found-start);
}

/**
 * @file        kernel/crt/string.cpp
 *
 * @brief       Native string operation hooks -- replaces recompiled PPC
 *              implementations of strncmp, strchr, lstrlenA, etc.
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 * @license     BSD 3-Clause License
 */
#include <algorithm>
#include <string_view>

namespace {
using Text=std::string_view;
constexpr U page=band3::nx2::guestmem::Arena::kPage;

U chunk(U start,U used,U left){
    const auto n=std::min(left,page-((start+used)%page));
    if(!band3::nx2::guestmem::ValidRange(start,size_t(used)+n))
        throw std::runtime_error("Discontinuous title CRT string");
    return n;
}
// Inspect one committed page at a time. A short string may end immediately
// before an unmapped page even when the caller supplies a large limit.
Text text(uint8_t* base,U address,U limit=UINT32_MAX){
    if(!limit)return {};
    const char* begin=nullptr;
    U used=0;
    while(used<limit){
        const U n=chunk(address,used,limit-used);
        const auto* p=reinterpret_cast<const char*>(bytes(base,address+used,n));
        if(!begin)begin=p;
        if(auto* zero=static_cast<const char*>(std::memchr(p,0,n)))
            return {begin,used+size_t(zero-p)};
        used+=n;
    }
    return {begin,used};
}
int lower(int c){return c>='A' && c<='Z'?c+('a'-'A'):c;}
// An early mismatch must not cause a read into the next page.
int compare(uint8_t* base,U a,U b,U limit,bool ignoreCase){
    for(U i=0;i<limit;){
        const U n=std::min(chunk(a,i,limit-i),chunk(b,i,limit-i));
        auto* p=bytes(base,a+i,n);
        auto* q=bytes(base,b+i,n);
        for(U j=0;j<n;++j){
            const int diff=ignoreCase?lower(p[j])-lower(q[j]):int(p[j])-int(q[j]);
            if(diff || !p[j])return diff;
        }
        i+=n;
    }
    return 0;
}
U alias(U address,size_t index){return index==Text::npos?0:address+U(index);}
void findChar(PPCContext& ctx,uint8_t* base,bool last){
    const auto a=ctx.r3.u32;
    const char c=char(ctx.r4.u8);
    auto s=text(base,a);
    ctx.r3.u64=alias(a,!c?s.size():last?s.rfind(c):s.find(c));
}
void fixedCopy(uint8_t* base,U dst,U src,U length,bool terminate){
    if(!length)return;
    auto* out=bytes(base,dst,length);
    auto value=text(base,src,length-U(terminate));
    if(!value.empty())std::memmove(out,value.data(),value.size());
    if(value.size()<length)std::memset(out+value.size(),0,length-value.size());
}
void append(uint8_t* base,U dst,U src,size_t prefix){
    auto value=text(base,src);
    const size_t size=prefix+value.size()+1;
    if(size>UINT32_MAX)throw std::runtime_error("Oversized title CRT string");
    auto* out=bytes(base,dst,U(size));
    std::memmove(out+prefix,value.data(),value.size()+1);
}
struct Cursor{uint8_t* arena;U pcr,next;};
// Each guest thread has a native worker. Keep only a guest address between
// tokenizer calls so the next read gets revalidated after any decommit.
thread_local Cursor token{};
}
extern "C" void band3_reset_crt_strings(){token={};}

REX_EXTERN(rexcrt_strncmp){
    ctx.r3.s64=compare(base,ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,false);
}
REX_EXTERN(rexcrt__stricmp){
    ctx.r3.s64=compare(base,ctx.r3.u32,ctx.r4.u32,UINT32_MAX,true);
}
REX_EXTERN(rexcrt_lstrcmpiA){rexcrt__stricmp(ctx,base);}
REX_EXTERN(rexcrt_strncpy){
    fixedCopy(base,ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,false);
    ctx.r3.u64=ctx.r3.u32;
}
REX_EXTERN(rexcrt_strchr){findChar(ctx,base,false);}
REX_EXTERN(rexcrt_strrchr){findChar(ctx,base,true);}
REX_EXTERN(rexcrt_strstr){
    const auto address=ctx.r3.u32;
    auto needle=text(base,ctx.r4.u32);
    ctx.r3.u64=needle.empty()?address:alias(address,text(base,address).find(needle));
}
REX_EXTERN(rexcrt_strtok){
    U address=ctx.r3.u32;
    if(!address && token.arena==base && token.pcr==ctx.r13.u32)address=token.next;
    token={};
    ctx.r3.u64=0;
    if(!address)return;
    auto value=text(base,address);
    auto delimiters=text(base,ctx.r4.u32);
    auto start=value.find_first_not_of(delimiters);
    if(start==Text::npos)return;
    auto end=value.find_first_of(delimiters,start);
    if(end!=Text::npos){
        *bytes(base,address+U(end),1)=0;
        token={base,ctx.r13.u32,address+U(end)+1};
    }
    ctx.r3.u64=address+U(start);
}
REX_EXTERN(rexcrt_strcpy_s){
    const auto dst=ctx.r3.u32,size=ctx.r4.u32,src=ctx.r5.u32;
    if(!dst || !size){ctx.r3.u64=22;return;}
    if(!src){*bytes(base,dst,1)=0;ctx.r3.u64=22;return;}
    auto value=text(base,src,size);
    if(value.size()==size){*bytes(base,dst,1)=0;ctx.r3.u64=34;return;}
    std::memmove(bytes(base,dst,U(value.size()+1)),value.data(),value.size()+1);
    ctx.r3.u64=0;
}
REX_EXTERN(rexcrt_lstrlenA){
    ctx.r3.u64=ctx.r3.u32?text(base,ctx.r3.u32).size():0;
}
REX_EXTERN(rexcrt_lstrcpyA){
    append(base,ctx.r3.u32,ctx.r4.u32,0);
    ctx.r3.u64=ctx.r3.u32;
}
REX_EXTERN(rexcrt_lstrcpynA){
    if(ctx.r5.s32>0)fixedCopy(base,ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,true);
    ctx.r3.u64=ctx.r3.u32;
}
REX_EXTERN(rexcrt_lstrcatA){
    append(base,ctx.r3.u32,ctx.r4.u32,text(base,ctx.r3.u32).size());
    ctx.r3.u64=ctx.r3.u32;
}
