// SPDX-License-Identifier: BSD-3-Clause
// Adapted from ReXGlue v0.10.1 xboxkrnl_{threading,rtl,error}.cpp,
// Copyright 2022 Ben Vanik and Xenia contributors. Modified by Tom Clay, 2026.
// See ../vendor/rexglue/LICENSE. The generated module already supplies its
// own import table, so expose the PPC entrypoints without a desktop registry.
#include <rex/ppc/context.h>
#include <rex/chrono/clock.h>
#if defined(__SWITCH2__)
#include "../guestmem/fold.h"
#endif
#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <vector>

namespace {
using rex::chrono::Clock;
constexpr uint32_t bad_argument=0xC000000D;
constexpr uint64_t day_ms=86400000;
constexpr uint64_t ticks_per_ms=10000;
constexpr std::chrono::sys_days epoch=std::chrono::year(1601)/1/1;

// As with the generated PPC load/store macros, the caller supplies an active
// guest map. Reject null and arithmetic wrap before touching the guest span.
// memcpy also handles unaligned PPC data without host alignment assumptions.
uint8_t* spanAt(uint8_t* base,uint32_t at,uint64_t n){
    if(!base || !at || n>0x100000000ull-at)return nullptr;
#if defined(__SWITCH2__)
    if(!band3::nx2::guestmem::ValidRange(at,n))return nullptr;
    return base+band3::nx2::guestmem::Offset(at);
#else
    return base+at;
#endif
}
template<typename T> T load(const uint8_t* p){
    T v;
    std::memcpy(&v,p,sizeof v);
    if constexpr(std::endian::native==std::endian::little)return std::byteswap(v);
    return v;
}
template<typename T> void put(uint8_t* p,T v){
    if constexpr(std::endian::native==std::endian::little)v=std::byteswap(v);
    std::memcpy(p,&v,sizeof v);
}
void initString(PPCContext& ctx,uint8_t* base,uint32_t unit){
    auto* header=spanAt(base,ctx.r3.u32,8);
    if(!header)return;
    const uint32_t start=ctx.r4.u32;
    if(!start){std::memset(header,0,8);return;}
    const uint32_t max_length=(65535u/unit-1)*unit;
    uint32_t size=0;
    while(size<max_length){
        auto* src=spanAt(base,start,size+unit);
        if(!src){std::memset(header,0,8);return;}
        if(!src[size] && (unit==1 || !src[size+1]))break;
        size+=unit;
    }
    put<uint16_t>(header,size);
    put<uint16_t>(header+2,size+unit);
    put<uint32_t>(header+4,start);
}
// SDK status tables, with the logging dependency removed.
#include "time_imports_status.inc"
}

REX_EXTERN(__imp__KeQueryPerformanceFrequency){
    (void)base;
    ctx.r3.u64=static_cast<uint32_t>(Clock::guest_tick_frequency());
}
REX_EXTERN(__imp__KeQuerySystemTime){
    if(auto* p=spanAt(base,ctx.r3.u32,8)) put<uint64_t>(p,Clock::QueryGuestSystemTime());
}

REX_EXTERN(__imp__RtlTimeToTimeFields){
    using namespace std::chrono;
    const auto* p=spanAt(base,ctx.r3.u32,8);
    auto* result=spanAt(base,ctx.r4.u32,16);
    if(!p || !result)return;
    uint64_t ticks=load<uint64_t>(p);
    if(ticks>INT64_MAX){std::memset(result,0,16);return;}
    // Converting to nanoseconds would overflow for the 1601 epoch.
    auto ms=ticks/ticks_per_ms;
    const auto date=epoch+days(static_cast<int>(ms/day_ms));
    const year_month_day ymd{date};
    const hh_mm_ss time{milliseconds(ms%day_ms)};
    put<uint16_t>(result,int(ymd.year()));
    put<uint16_t>(result+2,unsigned(ymd.month()));
    put<uint16_t>(result+4,unsigned(ymd.day()));
    put<uint16_t>(result+6,time.hours().count());
    put<uint16_t>(result+8,time.minutes().count());
    put<uint16_t>(result+10,time.seconds().count());
    put<uint16_t>(result+12,time.subseconds().count());
    put<uint16_t>(result+14,weekday{date}.c_encoding());
}

REX_EXTERN(__imp__RtlTimeFieldsToTime){
    using namespace std::chrono;
    const auto* p=spanAt(base,ctx.r3.u32,16);
    auto* result=spanAt(base,ctx.r4.u32,8);
    ctx.r3.u64=0;
    if(!p || !result)return;
    const auto y=load<uint16_t>(p),m=load<uint16_t>(p+2),d=load<uint16_t>(p+4);
    const auto hr=load<uint16_t>(p+6),min=load<uint16_t>(p+8);
    const auto sec=load<uint16_t>(p+10),ms=load<uint16_t>(p+12);
    if(y<1601 || y>32767 || m<1 || m>12 || d<1 || d>31 ||
       hr>23 || min>59 || sec>59 || ms>999)return;
    const year_month_day date{year(y),month(m),day(d)};
    if(!date.ok())return;
    const auto elapsed=static_cast<uint64_t>((sys_days(date)-epoch).count());
    const auto total_ms=elapsed*day_ms+((hr*60u+min)*60u+sec)*1000u+ms;
    if(total_ms>INT64_MAX/ticks_per_ms)return;
    put<uint64_t>(result,total_ms*ticks_per_ms);
    ctx.r3.u64=1;
}

REX_EXTERN(__imp__RtlNtStatusToDosError){
    (void)base;
    ctx.r3.u64=xeRtlNtStatusToDosError(ctx.r3.u32);
}
REX_EXTERN(__imp__RtlInitAnsiString){initString(ctx,base,1);}
REX_EXTERN(__imp__RtlInitUnicodeString){initString(ctx,base,2);}
REX_EXTERN(__imp__RtlFillMemoryUlong){
    const uint32_t len=ctx.r4.u32&~3u;
    auto* p=spanAt(base,ctx.r3.u32,len);
    if(p)for(uint32_t i=0;i<len;i+=4)put<uint32_t>(p+i,ctx.r5.u32);
}
REX_EXTERN(__imp__RtlCompareMemoryUlong){
    const uint32_t addr=ctx.r3.u32,len=ctx.r4.u32;
    const auto* p=spanAt(base,addr,len);
    ctx.r3.u64=0;
    if(!p || ((addr|len)&3u))return;
    // Return the number of matching words, as in the pinned SDK.
    uint32_t count=0;
    for(uint32_t i=0;i<len;i+=4)count+=load<uint32_t>(p+i)==ctx.r5.u32;
    ctx.r3.u64=count;
}

REX_EXTERN(__imp__RtlCompareStringN){
    const uint32_t n=std::min(ctx.r4.u32,ctx.r6.u32);
    const uint32_t first=ctx.r3.u32,second=ctx.r5.u32;
    ctx.r3.u64=0;
    // ASCII folding matches the C-locale bounded comparison from the SDK.
    const auto fold=[insensitive=ctx.r7.u32!=0](int c){
        return insensitive && c>='a' && c<='z' ? c-('a'-'A') : c;
    };
    for(uint32_t i=0;i<n;++i){
        // A 0xffff limit is common for a NUL-terminated string. Only
        // require the range actually visited, including the terminating NUL.
        const auto* a=spanAt(base,first,i+1);
        const auto* b=spanAt(base,second,i+1);
        if(!a || !b)return;
        int diff=fold(a[i])-fold(b[i]);
        if(diff || !a[i]){ctx.r3.u64=uint32_t(diff);return;}
    }
}

// v0.10.1 maps individual bytes to UTF-16 code units. This is deliberately
// single-byte conversion. Both routines receive lengths and return counts in bytes.
REX_EXTERN(__imp__RtlMultiByteToUnicodeN){
    const uint32_t n=std::min(ctx.r4.u32/2,ctx.r7.u32);
    auto* dst=spanAt(base,ctx.r3.u32,n*2);
    const auto* src=spanAt(base,ctx.r6.u32,n);
    auto* written=spanAt(base,ctx.r5.u32,4);
    ctx.r3.u64=bad_argument;
    if((n && (!dst || !src)) || (ctx.r5.u32 && !written))return;
    if(n){
        // Support overlapping buffers by first placing the single-byte input
        // in the low part of the output and expanding it backwards.
        std::memmove(dst,src,n);
        for(uint32_t i=n;i!=0;--i)put<uint16_t>(dst+(i-1)*2,dst[i-1]);
    }
    if(written)put<uint32_t>(written,n*2);
    ctx.r3.u64=0;
}
REX_EXTERN(__imp__RtlUnicodeToMultiByteN){
    const uint32_t n=std::min(ctx.r4.u32,ctx.r7.u32/2);
    auto* dst=spanAt(base,ctx.r3.u32,n);
    const auto* src=spanAt(base,ctx.r6.u32,n*2);
    auto* written=spanAt(base,ctx.r5.u32,4);
    ctx.r3.u64=bad_argument;
    if((n && (!dst || !src)) || (ctx.r5.u32 && !written))return;
    std::vector<uint8_t> temporary;
    if(n && dst>src && dst<src+n*2){
        temporary.assign(src,src+n*2);
        src=temporary.data();
    }
    for(uint32_t i=0;i<n;++i){
        auto ch=load<uint16_t>(src+i*2);
        dst[i]=ch<256?uint8_t(ch):uint8_t('?');
    }
    if(written)put<uint32_t>(written,n);
    ctx.r3.u64=0;
}
