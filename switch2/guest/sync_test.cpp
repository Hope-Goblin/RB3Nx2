// SPDX-License-Identifier: GPL-2.0-only
// Host test. Link sync.cpp and ../guestmem/arena.cpp with ReXGlue 0.10.1
// include paths and a C++23 compiler. No game code or files are needed.
#include "sync.h"
#include <rex/ppc/context.h>
#include <cassert>
#include <cstdio>
#include <functional>
#include <stdexcept>
#include <thread>

namespace band3::nx2 {
REX_EXTERN(__imp__RtlInitializeCriticalSection);
REX_EXTERN(__imp__RtlInitializeCriticalSectionAndSpinCount);
REX_EXTERN(__imp__RtlEnterCriticalSection);
REX_EXTERN(__imp__RtlTryEnterCriticalSection);
REX_EXTERN(__imp__RtlLeaveCriticalSection);
REX_EXTERN(__imp__KeEnterCriticalRegion);
REX_EXTERN(__imp__KeLeaveCriticalRegion);
REX_EXTERN(__imp__KeTlsAlloc);
REX_EXTERN(__imp__KeTlsFree);
REX_EXTERN(__imp__KeTlsSetValue);
REX_EXTERN(__imp__KeTlsGetValue);
}
using namespace band3::nx2;
int main(){
    constexpr uint32_t proc=0x70000000, pcr1=proc+0x1000, kt1=pcr1+0x1000, tls1=kt1+0x1000;
    constexpr uint32_t pcr2=proc+0x4000, kt2=pcr2+0x1000, tls2=kt2+0x1000;
    constexpr uint32_t cs=0xa0020000, alias=0xc0020000;
    guestmem::Arena arena;
    assert(arena.Reserve() && arena.Commit(proc,0x7000) && arena.Commit(cs,4096));
    auto* base=arena.Base();
    auto read=[&](uint32_t a){
        auto* p=arena.Translate(a,4);assert(p);
        return (uint32_t(p[0])<<24)|(uint32_t(p[1])<<16)|(uint32_t(p[2])<<8)|p[3];
    };
    PPCContext one{},two{};
    one.r13.u64=pcr1;two.r13.u64=pcr2;
    auto call=[&](PPCContext& ctx,PPCFunc* fn,uint32_t a=0,uint32_t b=0){
        ctx.r3.u64=a;ctx.r4.u64=b;fn(ctx,base);return ctx.r3.u64;
    };
    assert(call(one,__imp__KeTlsAlloc)==0xffffffff);
    assert(!BindSync(arena,proc,0) && !BindSync(arena,proc,257));
    assert(!BindSync(arena,proc+0x9000,1));
    assert(BindSync(arena,proc,35) && !BindSync(arena,proc,35));
    assert(!RegisterSyncThread(pcr1,kt1,kt1));
    assert(RegisterSyncThread(pcr1,kt1,tls1));
    assert(!RegisterSyncThread(pcr1,kt1,tls1));
    assert(!RegisterSyncThread(pcr2,kt2,tls1));
    assert(RegisterSyncThread(pcr2,kt2,tls2));
    assert(read(pcr1+0x100)==kt1 && read(kt1+0x68)==tls1 && read(kt1+0x84)==proc);
    assert(read(proc+0x30)==0xffffffff && read(proc+0x34)==0xe0000000 && read(proc+0x38)==0);
    for(unsigned i=0;i<35;++i)assert(call(one,__imp__KeTlsAlloc)==i);
    assert(call(two,__imp__KeTlsAlloc)==0xffffffff);
    assert(call(one,__imp__KeTlsSetValue,33,0x11223344)==1 && read(tls1+132)==0x11223344);
    assert(call(two,__imp__KeTlsGetValue,33)==0);
    assert(call(two,__imp__KeTlsSetValue,33,0x44556677)==1);
    assert(call(one,__imp__KeTlsGetValue,33)==0x11223344);
    assert(call(one,__imp__KeTlsFree,33)==1 && !read(tls1+132) && !read(tls2+132));
    assert(!call(two,__imp__KeTlsSetValue,33,1));
    assert(!call(two,__imp__KeTlsFree,33) && !call(one,__imp__KeTlsFree,0xffffffff));
    assert(call(two,__imp__KeTlsAlloc)==33);
    assert(!call(one,__imp__KeTlsSetValue,35,0x1234));
    call(one,__imp__KeEnterCriticalRegion);
    call(one,__imp__KeEnterCriticalRegion);
    assert(!UnregisterSyncThread(pcr1) && !UnbindSync());
    call(one,__imp__KeLeaveCriticalRegion);
    call(one,__imp__KeLeaveCriticalRegion);
    assert(read(kt1+0xb0)==0);
    assert(call(one,__imp__RtlInitializeCriticalSectionAndSpinCount,0x7efffff8,3)==0xc000000d);
    assert(call(one,__imp__RtlInitializeCriticalSectionAndSpinCount,cs,257)==0);
    assert(read(cs)==0x01020000 && read(cs+16)==0xffffffff);
    call(one,__imp__RtlEnterCriticalSection,cs);
    assert(read(cs+20)==1 && read(cs+24)==kt1);
    assert(call(one,__imp__RtlTryEnterCriticalSection,alias)==1 && read(cs+20)==2);
    assert(call(two,__imp__RtlTryEnterCriticalSection,cs)==0);
    assert(!UnregisterSyncThread(pcr1) && !UnbindSync());
    bool caught=false;
    try{call(two,__imp__RtlLeaveCriticalSection,alias);}
    catch(const std::runtime_error&){caught=true;}
    assert(caught && read(cs+20)==2);
    call(one,__imp__RtlLeaveCriticalSection,cs);
    call(one,__imp__RtlLeaveCriticalSection,alias);
    assert(!read(cs+24) && read(cs+16)==0xffffffff);
    call(two,__imp__RtlInitializeCriticalSection,cs);
    int shared=0;
    auto increment=[&](PPCContext& ctx,uint32_t addr){
        for(int i=0;i<5000;++i){
            call(ctx,__imp__RtlEnterCriticalSection,addr);
            ++shared;
            call(ctx,__imp__RtlLeaveCriticalSection,addr);
        }
    };
    std::thread a(increment,std::ref(one),cs), b(increment,std::ref(two),alias);
    a.join();b.join();
    assert(shared==10000 && !read(cs+24) && read(cs+16)==0xffffffff);
    assert(UnregisterSyncThread(pcr2) && !UnregisterSyncThread(pcr2));
    assert(call(two,__imp__KeTlsAlloc)==0xffffffff && UnbindSync());
    assert(BindSync(arena,proc) && RegisterSyncThread(pcr1,kt1,tls1));
    for(unsigned i=0;i<256;++i)assert(call(one,__imp__KeTlsAlloc)==i);
    assert(call(one,__imp__KeTlsAlloc)==0xffffffff);
    assert(UnbindSync());
    std::puts("PASS 11 sync exports, mapped PCR/KTHREAD, 35/256 TLS slots, recursion and 10000 two-thread increments");
}
