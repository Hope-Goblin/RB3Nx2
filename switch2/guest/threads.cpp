// SPDX-License-Identifier: BSD-3-Clause
// Adapted from ReXGlue 0.10.1 xboxkrnl_threading.cpp, xthread.cpp and
// xthread.h. Copyright 2022 Ben Vanik and Xenia contributors. Modified
// by Tom Clay, 2026. See ../vendor/rexglue/LICENSE.
#include "threads.h"
#include "worker_hooks.h"
#include <rex/ppc/context.h>
#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstring>
#include <mutex>
#include <stdexcept>
#ifdef __SWITCH2__
#include <rex/chrono/clock.h>
#include <switch.h>
#else
#include <thread>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif
#endif

namespace band3::nx2 {
namespace {
using U=std::uint32_t;
using T=std::uint64_t;
using B=std::uint8_t;
constexpr U bad_parameter=0xc000000d,bad_handle=0xc0000008,unsupported=0xc00000bb;
constexpr U dispatch_level=2;
constexpr T max_delay=5*10'000'000; // guest 100 ns ticks
constexpr T lock_wait_limit=1'000'000'000; // host nanoseconds
static_assert(std::endian::native==std::endian::little);
static_assert(std::atomic_ref<U>::is_always_lock_free && std::atomic_ref<U>::required_alignment<=4);

#ifdef __SWITCH2__
struct Gate {
    Mutex mutex;
    Gate(){mutexInit(&mutex);}
    void lock(){mutexLock(&mutex);}
    void unlock(){mutexUnlock(&mutex);}
} gate;
T nowNs(){return armTicksToNs(armGetSystemTick());}
T fileTime(){return rex::chrono::Clock::QueryGuestSystemTime();}
void pauseNs(T ns){svcSleepThread(static_cast<s64>(ns));}
using Worker=Handle;
Worker currentWorker(){return threadGetCurHandle();}
bool getPriority(int& out){return R_SUCCEEDED(svcGetThreadPriority(&out,currentWorker()));}
bool setPriority(int value){return R_SUCCEEDED(svcSetThreadPriority(currentWorker(),value));}
int nativePriority(int original,int level){
    // Lower native values have higher priority. The application may only
    // select priorities in its assigned mask. Never exceed that mask.
    u64 mask=0;
    if(R_FAILED(svcGetInfo(&mask,InfoType_PriorityMask,CUR_PROCESS_HANDLE,0)))
        throw std::runtime_error("Cannot read the allowed thread priorities");
    int result=original;
    const int step=level>0?-1:1;
    for(int i=original+step;i>=0 && i<64 && level;i+=step){
        if(!(mask & (T(1)<<i)))continue;
        result=i;
        level+=step;
    }
    return result;
}
int effectivePriority(int original,int actual){return std::clamp(original-actual,-2,2);}
#else
std::mutex gate;
T nowNs(){
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}
T fileTime(){
    using namespace std::chrono;
    return 116444736000000000ULL+
        duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count()/100;
}
void pauseNs(T ns){
    if(ns)std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
    else std::this_thread::yield();
}
using Worker=std::thread::id;
Worker currentWorker(){return std::this_thread::get_id();}
#ifdef _WIN32
bool getPriority(int& out){
    out=GetThreadPriority(GetCurrentThread());
    return out!=THREAD_PRIORITY_ERROR_RETURN;
}
bool setPriority(int value){return SetThreadPriority(GetCurrentThread(),value)!=0;}
int nativePriority(int,int level){return level;}
int effectivePriority(int,int actual){return actual;}
#endif
#endif

guestmem::Arena* memory=nullptr;
Worker owner{};
U active_calls=0;
#if defined(__SWITCH2__) || defined(_WIN32)
int original_priority=0;
bool changed_priority=false;
#endif
U read(const B* p){U x;std::memcpy(&x,p,4);return std::byteswap(x);}
void write(B* p,U x){x=std::byteswap(x);std::memcpy(p,&x,4);}

// Pin the binding across a sleep or spin without holding the host mutex.
// Startup owns all mappings. Other workers may use distinct PCRs for
// synchronization but cannot adjust the launching worker's priority.
struct Call {
    guestmem::Arena* arena=nullptr;
    B* pcr=nullptr;
    B* thread=nullptr;
    U object=0;
    Call(B* base,U address){
        std::lock_guard lock(gate);
        if(!memory || !base || base!=memory->Base() || (address&3))return;
        pcr=memory->Translate(address,0x110);
        if(!pcr)return;
        object=read(pcr+0x100);
        if(object&3)return;
        thread=memory->Translate(object,0xc0);
        if(!thread || !memory->Translate(read(thread+0x68),4) ||
           !memory->Translate(read(thread+0x84),0x60))return;
        arena=memory;
        ++active_calls;
    }
    Call(const Call&)=delete;
    Call& operator=(const Call&)=delete;
    ~Call(){if(arena){std::lock_guard lock(gate);--active_calls;}}
};

U delay(PPCContext& ctx,B* base){
    Call call(base,ctx.r13.u32);
    if(!call.arena || ctx.r3.u32>1 || call.pcr[0x18]>=dispatch_level)return bad_parameter;
    if(ctx.r4.u32)return unsupported; // No APC delivery.
    const auto* data=call.arena->Translate(ctx.r5.u32,8);
    if(!data)return bad_parameter;
    T ticks;
    std::memcpy(&ticks,data,8);
    ticks=std::byteswap(ticks);
    if(ticks>>63)ticks=0-ticks; // unsigned magnitude includes INT64_MIN
    else if(ticks){
        const T now=fileTime();
        if(!now)return 0xc0000001;
        ticks=ticks>now?ticks-now:0;
    }
    if(ticks>max_delay)return unsupported;
    if(workerHooks.delay){workerHooks.delay(ctx.r13.u32,ticks*100);return 0;}
    if(!ticks){pauseNs(0);return 0;}
    const T start=nowNs(),budget=ticks*100;
    T elapsed=0;
    do {
        pauseNs(budget-elapsed);
        elapsed=nowNs()-start;
    }while(elapsed<budget);
    return 0;
}

U spin(PPCContext& ctx,B* base,bool acquire,bool change_level){
    const U self=ctx.r13.u32,addr=ctx.r3.u32;
    Call call(base,self);
    auto* word=call.arena && !(addr&3)?call.arena->Translate(addr,4):nullptr;
    if(!word)throw std::runtime_error("Invalid guest spinlock or thread");
    auto& irql=call.pcr[0x18];
    const U old=irql,owner_be=std::byteswap(self);
    std::atomic_ref<U> lock(*reinterpret_cast<U*>(word));
    if(!acquire){
        if(old<dispatch_level || (change_level && ctx.r4.u32>dispatch_level))
            throw std::runtime_error("Invalid spinlock release IRQL");
        U expected=owner_be;
        if(!lock.compare_exchange_strong(expected,0,std::memory_order_release,
                                         std::memory_order_relaxed))
            throw std::runtime_error("Spinlock release by non-owner");
        if(change_level)irql=B(ctx.r4.u32);
        return 0;
    }
    if(change_level?old>dispatch_level:old<dispatch_level)
        throw std::runtime_error("Invalid spinlock acquire IRQL");
    const T start=nowNs();
    for(unsigned retry=0;;++retry){
        U expected=0;
        if(lock.compare_exchange_strong(expected,owner_be,std::memory_order_acquire,
                                         std::memory_order_relaxed))break;
        if(expected==owner_be)throw std::runtime_error("Recursive guest spinlock");
        if(nowNs()-start>=lock_wait_limit)throw std::runtime_error("Guest spinlock timed out");
        if(retry>=16)pauseNs(retry<24?0:100'000);
    }
    if(change_level)irql=dispatch_level;
    return old;
}

U affinity(PPCContext& ctx,B* base){
    Call call(base,ctx.r13.u32);
    const U mask=ctx.r4.u32;
    if(!std::has_single_bit(mask) || mask>0x20)return bad_parameter;
    if(!call.arena)return bad_handle;
    if(call.object!=ctx.r3.u32){
        if(workerHooks.affinity)return workerHooks.affinity(ctx.r3.u32,mask,ctx.r5.u32);
        return bad_handle;
    }
    auto& cpu=call.thread[0xbf];
    if(cpu>=6)return bad_parameter;
    if(ctx.r5.u32){
        auto* previous=call.arena->Translate(ctx.r5.u32,4);
        if(!previous)return bad_parameter;
        write(previous,1u<<cpu);
    }
    // These are Xenon logical processor numbers. The desktop SDK's
    // optional physical host affinity mapping is disabled here.
    cpu=B(std::countr_zero(mask));
    call.pcr[0x10c]=cpu;
    return 0;
}

#if defined(__SWITCH2__) || defined(_WIN32)
U priority(PPCContext& ctx,B* base,bool change){
    Call call(base,ctx.r13.u32);
    U previous=0;
    if(call.arena && workerHooks.priority && workerHooks.priority(ctx.r3.u32,change,ctx.r4.u32,previous))
        return previous;
    if(!call.arena || call.object!=ctx.r3.u32 || currentWorker()!=owner)
        throw std::runtime_error("Unsupported thread priority target");
    int actual;
    if(!getPriority(actual))throw std::runtime_error("Cannot query startup worker priority");
    if(!changed_priority)original_priority=actual;
    const auto result=effectivePriority(original_priority,actual);
    if(change){
        const auto increment=std::bit_cast<std::int32_t>(ctx.r4.u32);
        const int level=increment>34?2:increment>17?1:increment< -34?-2:increment< -17?-1:0;
        const auto target=nativePriority(original_priority,level);
        if(actual!=target && !setPriority(target))
            throw std::runtime_error("Cannot set startup worker priority");
        changed_priority=target!=original_priority;
        call.thread[0x70]=B(std::clamp(increment,0,31));
    }
    return U(result);
}
#endif
} // namespace

bool BindThreads(guestmem::Arena& arena){
    std::lock_guard lock(gate);
    if(memory || !arena.Base())return false;
    owner=currentWorker();
    memory=&arena;
    return true;
}
bool UnbindThreads(){
    std::lock_guard lock(gate);
    if(!memory)return true;
    if(active_calls || currentWorker()!=owner)return false;
    bool restored=true;
#if defined(__SWITCH2__) || defined(_WIN32)
    if(changed_priority)restored=setPriority(original_priority);
    changed_priority=false;
#endif
    owner={};
    memory=nullptr;
    return restored;
}
REX_EXTERN(__imp__KeDelayExecutionThread){ctx.r3.u64=delay(ctx,base);}
// ReXGlue 0.10.1 leaves the caller's 19-word ME packet intact. This is
// the synchronous normal-routine no-op, not an APC queue operation.
REX_EXTERN(__imp__KiApcNormalRoutineNop){
    Call call(base,ctx.r13.u32);
    if(!call.arena || ctx.r4.u32!=19 || (ctx.r3.u32&3) ||
       !call.arena->Translate(ctx.r3.u32,19*4))
        throw std::runtime_error("Unsupported graphics initialization packet");
    ctx.r3.u64=0;
}
REX_EXTERN(__imp__KfAcquireSpinLock){ctx.r3.u64=spin(ctx,base,true,true);}
REX_EXTERN(__imp__KfReleaseSpinLock){spin(ctx,base,false,true);}
REX_EXTERN(__imp__KeAcquireSpinLockAtRaisedIrql){spin(ctx,base,true,false);}
REX_EXTERN(__imp__KeReleaseSpinLockFromRaisedIrql){spin(ctx,base,false,false);}
REX_EXTERN(__imp__KeSetAffinityThread){ctx.r3.u64=affinity(ctx,base);}
#if defined(__SWITCH2__) || defined(_WIN32)
REX_EXTERN(__imp__KeQueryBasePriorityThread){ctx.r3.u64=priority(ctx,base,false);}
REX_EXTERN(__imp__KeSetBasePriorityThread){ctx.r3.u64=priority(ctx,base,true);}
#endif
REX_EXTERN(__imp__KeInitializeDpc){
    Call call(base,ctx.r13.u32);
    auto* dpc=call.arena?call.arena->Translate(ctx.r3.u32,28):nullptr;
    if(!dpc)throw std::runtime_error("Invalid guest DPC");
    write(dpc,19u<<16); // type, selected CPU, desired CPU
    write(dpc+0xc,ctx.r4.u32);
    write(dpc+0x10,ctx.r5.u32);
}
} // namespace band3::nx2
