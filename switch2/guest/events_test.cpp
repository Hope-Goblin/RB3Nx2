// SPDX-License-Identifier: GPL-2.0-only
// Host test. Link events.cpp and ../guestmem/arena.cpp with ReXGlue 0.10.1
// include paths, a C++23 compiler and host thread support.
#include "events.h"
#include "worker_hooks.h"
#include <rex/ppc/context.h>
#include <array>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <thread>

namespace band3::nx2 {
REX_EXTERN(__imp__NtCreateEvent);
REX_EXTERN(__imp__NtCreateTimer);
REX_EXTERN(__imp__NtSetTimerEx);
REX_EXTERN(__imp__NtCancelTimer);
REX_EXTERN(__imp__NtCreateMutant);
REX_EXTERN(__imp__NetDll_WSACreateEvent);
REX_EXTERN(__imp__NetDll_WSACloseEvent);
REX_EXTERN(__imp__NetDll_WSAWaitForMultipleEvents);
REX_EXTERN(__imp__NetDll_WSAResetEvent);
REX_EXTERN(__imp__NtReleaseMutant);
REX_EXTERN(__imp__NtCreateSemaphore);
REX_EXTERN(__imp__NtReleaseSemaphore);
REX_EXTERN(__imp__NtSetEvent);
REX_EXTERN(__imp__NtClearEvent);
REX_EXTERN(__imp__NtWaitForSingleObjectEx);

void testEvents(){
    using namespace std::chrono;
    using U=std::uint32_t;
    using T=std::uint64_t;
    constexpr U output=0xc0002000,alias=0xa0002000,attr=output+8,prev=output+32;
    constexpr U poll=output+40,deadline=output+48,unmapped=output+4096;
    constexpr U timeout=0x102,bad_handle=0xc0000008,bad_parameter=0xc000000d;
    constexpr U unsupported=0xc00000bb;
    guestmem::Arena arena;
    assert(!BindEvents(arena));
    assert(arena.Reserve() && arena.Commit(output,4096));
    auto* base=arena.Base();
    auto read=[&](U address){
        auto* p=arena.Translate(address,4);assert(p);
        return (U(p[0])<<24)|(U(p[1])<<16)|(U(p[2])<<8)|p[3];
    };
    auto put=[&](U address,T n,int bytes=8){
        auto* p=arena.Translate(address,bytes);assert(p);
        while(bytes){p[--bytes]=n&0xff;n>>=8;}
    };
    auto call=[&](PPCFunc* fn,U a,U b=0,U c=0,U d=0){
        PPCContext ctx{};
        ctx.r3.u64=a;ctx.r4.u64=b;ctx.r5.u64=c;ctx.r6.u64=d;
        fn(ctx,base);
        return ctx.r3.u64;
    };
    auto wait=[&](U handle,U ptr){
        return call(__imp__NtWaitForSingleObjectEx,handle,1,0,ptr);
    };
    put(poll,0);
    assert(call(__imp__NtCreateEvent,output)==bad_parameter);
    assert(BindEvents(arena) && !BindEvents(arena));
    auto as=[&](U pcr,PPCFunc* fn,U handle,U owner=0,U limit=0){
        PPCContext ctx{};
        ctx.r13.u64=pcr;ctx.r3.u64=handle;ctx.r5.u64=owner;ctx.r6.u64=limit;
        fn(ctx,base);
        return ctx.r3.u32;
    };
    assert(!as(1,__imp__NtCreateMutant,output,1));
    const U mutex=read(alias);
    assert(call(__imp__NtSetEvent,mutex)==bad_handle);
    assert(!as(1,__imp__NtWaitForSingleObjectEx,mutex,0,poll));
    assert(as(2,__imp__NtReleaseMutant,mutex)==0xc0000046);
    assert(!as(1,__imp__NtReleaseMutant,mutex));
    assert(as(2,__imp__NtWaitForSingleObjectEx,mutex,0,poll)==timeout);
    put(deadline,-10'000'000LL);
    std::thread contender([&]{
        assert(!as(2,__imp__NtWaitForSingleObjectEx,mutex,0,deadline));
        assert(!as(2,__imp__NtWaitForSingleObjectEx,mutex,0,poll));
        AbandonMutants(2);
    });
    std::this_thread::sleep_for(5ms);
    assert(!as(1,__imp__NtReleaseMutant,mutex));
    contender.join();
    assert(as(1,__imp__NtWaitForSingleObjectEx,mutex,0,poll)==0x80);
    assert(!as(1,__imp__NtReleaseMutant,mutex));
    assert(CloseEventHandle(mutex));
    for(U type:{0u,1u}){
        assert(!call(__imp__NtCreateTimer,output,0,type));
        U timer=read(alias);
        assert(call(__imp__NtSetEvent,timer)==bad_handle);
        assert(wait(timer,poll)==timeout);
        PPCContext t{};
        auto arm=[&](U period){
            put(prev,-30'000LL);
            t.r3.u64=timer;t.r4.u64=prev;t.r6.u64=1;t.r9.u64=period;
            __imp__NtSetTimerEx(t,base);
            assert(!t.r3.u32);
        };
        arm(0);
        assert(!wait(timer,deadline));
        assert(wait(timer,poll)==(type?timeout:0));
        arm(4);
        assert(!wait(timer,deadline) && !wait(timer,deadline));
        assert(!call(__imp__NtCancelTimer,timer,prev));
        arm(0);
        assert(!call(__imp__NtCancelTimer,timer,prev));
        std::this_thread::sleep_for(5ms);
        assert(wait(timer,poll)==timeout);
        assert(CloseEventHandle(timer));
    }
    const U evt=call(__imp__NetDll_WSACreateEvent,0);
    assert(evt);
    static U yields=0;
    workerHooks.delay=[](U pcr,T duration){
        assert(pcr==0x70001000 && duration==100000);
        ++yields;
        PumpEventTimers(); // Re-enter the event lock, which must be free.
    };
    auto signal=[&](U h,U lr,U caller){
        PPCContext ctx{};
        ctx.r3.u64=h;ctx.r12.u64=caller;ctx.r13.u64=0x70001000;ctx.lr=lr;
        __imp__NtSetEvent(ctx,base);
        return ctx.r3.u32;
    };
    assert(signal(0,0x8283d3d4,0x82bb44c4)==bad_handle && !yields);
    assert(!signal(evt,0,0x82bb44c4) && !yields);
    assert(!signal(evt,0x8283d3d4,0) && !yields);
    assert(!signal(evt,0x8283d3d4,0x82bb44c4) && yields==1);
    workerHooks.delay=nullptr;
    assert(call(__imp__NetDll_WSAResetEvent,evt)==1);
    put(output,evt,4);
    assert(call(__imp__NetDll_WSAWaitForMultipleEvents,1,alias,0,0)==timeout);
    assert(!call(__imp__NtSetEvent,evt));
    assert(!call(__imp__NetDll_WSAWaitForMultipleEvents,1,alias,1,1));
    assert(!call(__imp__NetDll_WSAWaitForMultipleEvents,1,alias,0,0));
    assert(call(__imp__NetDll_WSAResetEvent,evt)==1);
    assert(call(__imp__NetDll_WSAWaitForMultipleEvents,1,alias,1,1)==timeout);
    assert(call(__imp__NetDll_WSACloseEvent,evt)==1);
    assert(call(__imp__NetDll_WSACloseEvent,evt)==0);
    assert(call(__imp__NtCreateSemaphore,output,0,3,2)==bad_parameter);
    assert(call(__imp__NtCreateSemaphore,output,0,1,2)==0);
    auto sem=read(output);
    assert(call(__imp__NtSetEvent,sem)==bad_handle);
    assert(!wait(sem,poll) && wait(sem,poll)==timeout);
    assert(call(__imp__NtReleaseSemaphore,sem,2,prev)==0 && read(prev)==0);
    assert(call(__imp__NtReleaseSemaphore,sem,1)==0xc000012b);
    assert(!wait(sem,poll) && !wait(sem,poll) && wait(sem,poll)==timeout);
    assert(CloseEventHandle(sem));
    assert(call(__imp__NtCreateEvent,unmapped)==bad_parameter);
    assert(call(__imp__NtCreateEvent,output,unmapped)==bad_parameter);
    assert(call(__imp__NtCreateEvent,output,0,2)==bad_parameter);
    put(attr,attr+16);
    put(attr+16,1,2);
    assert(call(__imp__NtCreateEvent,output,attr)==unsupported);
    put(attr,0);
    put(attr+8,0x40,4);
    assert(call(__imp__NtCreateEvent,output,attr,0,0)==0);
    const U manual=read(alias);
    assert((manual>>24)==0x5b && wait(manual,poll)==timeout);
    assert(wait(manual,0)==unsupported);
    assert(call(__imp__NtSetEvent,manual,unmapped)==bad_parameter);
    assert(wait(manual,poll)==timeout);
    assert(call(__imp__NtSetEvent,manual,prev)==0 && read(prev)==0);
    assert(call(__imp__NtSetEvent,manual,prev)==0 && read(prev)==1);
    assert(!wait(manual,poll) && !wait(manual,0));
    assert(!call(__imp__NtClearEvent,manual) && wait(manual,poll)==timeout);
    assert(call(__imp__NtCreateEvent,output,0,1,1)==0);
    const U automatic=read(alias);
    assert(automatic!=manual);
    assert(wait(automatic,unmapped-4)==bad_parameter);
    assert(call(__imp__NtWaitForSingleObjectEx,automatic,1,1,poll)==unsupported);
    assert(!wait(automatic,0) && wait(automatic,poll)==timeout);
    assert(!call(__imp__NtSetEvent,automatic) && !call(__imp__NtSetEvent,automatic));
    assert(!wait(automatic,poll) && wait(automatic,poll)==timeout);
    put(deadline,1);
    assert(wait(automatic,deadline)==timeout);
    put(deadline,1ULL<<63);
    assert(wait(automatic,deadline)==unsupported);
    put(deadline,-50'000LL);
    auto start=steady_clock::now();
    assert(wait(automatic,deadline)==timeout && steady_clock::now()-start>=5ms);
    put(deadline,116444736000000000ULL+
        duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count()/100+50'000);
    assert(wait(automatic,deadline)==timeout);

    // Race concurrent waiters against one signal. Even if the signal
    // arrives before their waits, the same number must be satisfied.
    put(deadline,-1'000'000LL);
    for(auto event:{manual,automatic}){
        std::atomic<unsigned> entered=0,successes=0;
        std::array<std::thread,3> threads;
        for(auto& t:threads)t=std::thread([&]{
            ++entered;
            auto status=wait(event,deadline);
            assert(status==0 || status==timeout);
            if(!status)++successes;
        });
        while(entered!=threads.size())std::this_thread::yield();
        std::this_thread::sleep_for(4ms);
        assert(!call(__imp__NtSetEvent,event));
        for(auto& t:threads)t.join();
        assert(successes==(event==manual?3u:1u));
    }
    put(deadline,-10'000'000LL);
    std::thread blocked([&]{assert(wait(automatic,deadline)==bad_handle);});
    std::this_thread::sleep_for(5ms);
    assert(CloseEventHandle(automatic));
    blocked.join();
    assert(!CloseEventHandle(automatic) && !CloseEventHandle(0x5a000001));
    assert(call(__imp__NtClearEvent,automatic)==bad_handle);
    assert(call(__imp__NtSetEvent,automatic)==bad_handle);
    assert(UnbindEvents() && BindEvents(arena));
    assert(wait(manual,poll)==bad_handle && UnbindEvents());
    std::puts("NT event imports, timed waits, folded addresses and event close passed");
}
} // namespace band3::nx2

int main(){band3::nx2::testEvents();}
