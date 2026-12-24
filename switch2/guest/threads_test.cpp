// SPDX-License-Identifier: GPL-2.0-only
// Host test. Link threads.cpp, sync.cpp, and ../guestmem/arena.cpp with
// ReXGlue 0.10.1 include paths and a C++23 compiler.
#include "threads.h"
#include "sync.h"
#include <rex/ppc/context.h>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace band3::nx2 {
REX_EXTERN(__imp__KeDelayExecutionThread);
REX_EXTERN(__imp__KiApcNormalRoutineNop);
REX_EXTERN(__imp__KfAcquireSpinLock);
REX_EXTERN(__imp__KfReleaseSpinLock);
REX_EXTERN(__imp__KeAcquireSpinLockAtRaisedIrql);
REX_EXTERN(__imp__KeReleaseSpinLockFromRaisedIrql);
REX_EXTERN(__imp__KeSetAffinityThread);
REX_EXTERN(__imp__KeInitializeDpc);
#ifdef _WIN32
REX_EXTERN(__imp__KeQueryBasePriorityThread);
REX_EXTERN(__imp__KeSetBasePriorityThread);
#endif

void testThreads(){
    using namespace std::chrono;
    using U=std::uint32_t;
    using T=std::uint64_t;
    constexpr U proc=0x70000000, pcr1=proc+0x1000,kt1=pcr1+0x1000,tls1=kt1+0x1000;
    constexpr U pcr2=proc+0x4000,kt2=pcr2+0x1000,tls2=kt2+0x1000;
    constexpr U lock=0xa0020000,alias=0xc0020000,prev=alias+16,interval=alias+24,dpc=alias+32;
    constexpr U bad_parameter=0xc000000d,bad_handle=0xc0000008,unsupported=0xc00000bb;
    guestmem::Arena arena;
    assert(!BindThreads(arena));
    assert(arena.Reserve() && arena.Commit(proc,0x7000) && arena.Commit(lock,4096));
    assert(BindSync(arena,proc,64) && RegisterSyncThread(pcr1,kt1,tls1) &&
           RegisterSyncThread(pcr2,kt2,tls2));
    auto* base=arena.Base();
    PPCContext one{},two{};
    one.r13.u64=pcr1;two.r13.u64=pcr2;
    auto call=[&](PPCContext& ctx,PPCFunc* fn,U a=0,U b=0,U c=0){
        ctx.r3.u64=a;ctx.r4.u64=b;ctx.r5.u64=c;
        fn(ctx,base);
        return ctx.r3.u64;
    };
    auto read=[&](U addr){
        const auto* p=arena.Translate(addr,4);assert(p);
        return (U(p[0])<<24)|(U(p[1])<<16)|(U(p[2])<<8)|p[3];
    };
    auto put=[&](U addr,T value){
        auto* p=arena.Translate(addr,8);assert(p);
        for(int i=7;i>=0;--i){p[i]=value&255;value>>=8;}
    };
    auto fails=[](auto fn){
        try{fn();}catch(const std::runtime_error&){return true;}
        return false;
    };
    assert(fails([&]{call(one,__imp__KfAcquireSpinLock,lock);}));
    assert(BindThreads(arena) && !BindThreads(arena));
    *arena.Translate(dpc,1)=0x35;
    assert(call(one,__imp__KiApcNormalRoutineNop,dpc,19)==0 && *arena.Translate(dpc,1)==0x35);
    assert(fails([&]{call(one,__imp__KiApcNormalRoutineNop,dpc,18);}));
    *arena.Translate(dpc,1)=0;
    auto& irql=*arena.Translate(pcr1+0x18,1);
    irql=1;
    assert(call(one,__imp__KfAcquireSpinLock,lock)==1 && irql==2 && read(alias)==pcr1);
    assert(fails([&]{call(one,__imp__KfAcquireSpinLock,alias);}));
    assert(fails([&]{call(one,__imp__KfReleaseSpinLock,alias,3);}));
    *arena.Translate(pcr2+0x18,1)=2;
    assert(fails([&]{call(two,__imp__KeReleaseSpinLockFromRaisedIrql,lock);}));
    *arena.Translate(pcr2+0x18,1)=0;
    call(one,__imp__KeAcquireSpinLockAtRaisedIrql,lock+4);
    assert(read(alias+4)==pcr1);
    call(one,__imp__KeReleaseSpinLockFromRaisedIrql,alias+4);
    assert(!read(lock+4) && irql==2);
    assert(call(one,__imp__KeDelayExecutionThread,1,0,interval)==bad_parameter);
    call(one,__imp__KfReleaseSpinLock,alias,1);
    assert(!read(lock) && irql==1);
    irql=0;
    assert(fails([&]{call(one,__imp__KfAcquireSpinLock,lock+1);}));
    assert(fails([&]{call(one,__imp__KfAcquireSpinLock,lock+4096);}));
    assert(fails([&]{call(one,__imp__KeAcquireSpinLockAtRaisedIrql,lock);}));
    int count=0;
    auto worker=[&](PPCContext& ctx,U word){
        for(int i=0;i<5000;++i){
            auto before=call(ctx,__imp__KfAcquireSpinLock,word);
            assert(before==0);
            ++count;
            call(ctx,__imp__KfReleaseSpinLock,word,U(before));
        }
    };
    std::thread other([&]{
        assert(!UnbindThreads());
#ifdef _WIN32
        assert(fails([&]{call(two,__imp__KeSetBasePriorityThread,kt2,40);}));
#endif
        worker(two,alias);
    });
    worker(one,lock);
    other.join();
    assert(count==10000 && !read(alias) && !irql);
    // A stranded owner must never hang startup, lose ownership or leave
    // the rejected caller at dispatch level.
    assert(!call(two,__imp__KfAcquireSpinLock,lock));
    const auto stuck=steady_clock::now();
    assert(fails([&]{call(one,__imp__KfAcquireSpinLock,alias);}));
    assert(steady_clock::now()-stuck>=1s && read(alias)==pcr2 && irql==0);
    call(two,__imp__KfReleaseSpinLock,lock,0);
    assert(call(one,__imp__KeSetAffinityThread,kt2,1,prev)==bad_handle);
    assert(call(one,__imp__KeSetAffinityThread,kt1,3,prev)==bad_parameter);
    assert(call(one,__imp__KeSetAffinityThread,kt1,64,prev)==bad_parameter);
    assert(call(one,__imp__KeSetAffinityThread,kt1,2,lock+4096)==bad_parameter);
    assert(!call(one,__imp__KeSetAffinityThread,kt1,32,prev) && read(prev)==1);
    assert(*arena.Translate(kt1+0xbf,1)==5 && *arena.Translate(pcr1+0x10c,1)==5);
    assert(!call(one,__imp__KeSetAffinityThread,kt1,1,prev) && read(prev)==32);
    put(dpc+4,0x1234);
    call(one,__imp__KeInitializeDpc,dpc,0x82301000,0xdeadbeef);
    assert(read(dpc)==19u<<16 && read(dpc+8)==0x1234);
    assert(read(dpc+12)==0x82301000 && read(dpc+16)==0xdeadbeef);
    assert(fails([&]{call(one,__imp__KeInitializeDpc,lock+4096-24);}));
    assert(call(one,__imp__KeDelayExecutionThread,1,1,interval)==unsupported);
    assert(call(one,__imp__KeDelayExecutionThread,1,0,0)==bad_parameter);
    put(interval,1ULL<<63);
    assert(call(one,__imp__KeDelayExecutionThread,1,0,interval)==unsupported);
    put(interval,0);
    assert(!call(one,__imp__KeDelayExecutionThread,0,0,interval));
    put(interval,-50'000LL);
    const auto start=steady_clock::now();
    assert(!call(one,__imp__KeDelayExecutionThread,1,0,interval));
    assert(steady_clock::now()-start>=5ms);
    put(interval,116444736000000000ULL+
        duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count()/100+50'000);
    assert(!call(one,__imp__KeDelayExecutionThread,1,0,interval));
#ifdef _WIN32
    const int saved=GetThreadPriority(GetCurrentThread());
    assert(saved!=THREAD_PRIORITY_ERROR_RETURN);
    assert(call(one,__imp__KeQueryBasePriorityThread,kt1)==U(saved));
    assert(call(one,__imp__KeSetBasePriorityThread,kt1,U(-20))==U(saved));
    assert(GetThreadPriority(GetCurrentThread())==THREAD_PRIORITY_BELOW_NORMAL);
    assert(call(one,__imp__KeQueryBasePriorityThread,kt1)==U(-1));
    assert(call(one,__imp__KeSetBasePriorityThread,kt1,12)==U(-1));
    assert(*arena.Translate(kt1+0x70,1)==12);
    assert(!call(one,__imp__KeSetBasePriorityThread,kt1,U(-40)));
    assert(GetThreadPriority(GetCurrentThread())==THREAD_PRIORITY_LOWEST);
#endif
    assert(UnbindThreads());
#ifdef _WIN32
    assert(GetThreadPriority(GetCurrentThread())==saved);
#endif
    assert(call(one,__imp__KeDelayExecutionThread,0,0,interval)==bad_parameter);
    assert(BindThreads(arena) && UnbindThreads());
    assert(UnbindSync());
    std::puts("Thread imports, 10000 contended increments, timed delay and cleanup passed");
}
} // namespace band3::nx2

int main(){band3::nx2::testThreads();}
