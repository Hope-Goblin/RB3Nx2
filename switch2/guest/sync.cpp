// SPDX-License-Identifier: BSD-3-Clause
// Adapted from ReXGlue 0.10.1 xboxkrnl_rtl.cpp, xboxkrnl_threading.cpp,
// kernel_state.cpp and xthread.cpp. Copyright 2022 Ben Vanik and Xenia
// contributors. Modified by Tom Clay, 2026. See ../vendor/rexglue/LICENSE.
#include "sync.h"
#include "worker_hooks.h"
#include <rex/ppc/context.h>
#include <algorithm>
#include <bit>
#include <cstring>
#include <chrono>
#include <map>
#include <mutex>
#include <stdexcept>
#ifdef __SWITCH2__
#include <switch.h>
#else
#include <condition_variable>
#endif

namespace band3::nx2 {
namespace {
using U = std::uint32_t;
using B = std::uint8_t;
constexpr U process_size=0x60, pcr_size=0x104, thread_size=0xab0, cs_size=28;
constexpr U invalid_parameter=0xc000000d, invalid_slot=0xffffffff;

// A single guard serializes modifications to the shared process bitmap
// and critical section bookkeeping. A wait releases it while sleeping.
#ifdef __SWITCH2__
struct Gate {
    Mutex mutex;
    CondVar changed;
    Gate(){mutexInit(&mutex);condvarInit(&changed);}
    void lock(){mutexLock(&mutex);}
    void unlock(){mutexUnlock(&mutex);}
    void wait(std::unique_lock<Gate>&){
        if(R_FAILED(condvarWait(&changed,&mutex)))throw std::runtime_error("Critical section wait failed");
    }
    void waitSlice(std::unique_lock<Gate>&){
        const auto rc=condvarWaitTimeout(&changed,&mutex,parallelSlice);
        if(R_FAILED(rc) && rc!=0xea01)throw std::runtime_error("Critical section wait failed");
    }
    void notify(){condvarWakeAll(&changed);}
} gate;
#else
struct Gate : std::mutex {
    std::condition_variable_any changed;
    void wait(std::unique_lock<Gate>& lock){changed.wait(lock);}
    void waitSlice(std::unique_lock<Gate>& lock){changed.wait_for(lock,std::chrono::nanoseconds(parallelSlice));}
    void notify(){changed.notify_all();}
} gate;
#endif

struct Thread {
    U object, tls, held=0;
    bool waiting=false;
};
struct Section {
    U owner=0, depth=0, waiters=0;
};
guestmem::Arena* memory=nullptr;
U process=0, slots=0;
std::map<U,Thread> threads;
// Canonical offsets let different guest aliases address one lock. Only
// active sections consume bookkeeping. The 360 never deletes its sections.
std::map<std::size_t,Section> sections;

U native(const B* p){U x;std::memcpy(&x,p,4);return x;}
void native(B* p,U x){std::memcpy(p,&x,4);}
U read(const B* p){return std::byteswap(native(p));}
void write(B* p,U x){native(p,std::byteswap(x));}
static_assert(std::endian::native==std::endian::little);
B* view(U addr,U bytes){
    return memory && !(addr&3) ? memory->Translate(addr,bytes) : nullptr;
}
bool ready(const B* base){return memory && base && memory->Base()==base;}
Thread* current(PPCContext& ctx, B* base) {
    if(!ready(base))return nullptr;
    const auto pcr=ctx.r13.u32;
    const auto it=threads.find(pcr);
    if(it==threads.end())return nullptr;
    auto* p=view(pcr,pcr_size);
    auto& t=it->second;
    auto* k=view(t.object,thread_size);
    if(!p || !k || read(p+0x100)!=t.object || read(k+0x84)!=process ||
       read(k+0x68)!=t.tls)return nullptr;
    return &t;
}
bool overlaps(U a,U as,U b,U bs){
    auto l=guestmem::Offset(a),r=guestmem::Offset(b);
    return l<r+bs && r<l+as;
}
bool reserved(U addr,U bytes){
    if(overlaps(addr,bytes,process,process_size))return true;
    for(const auto& [pcr,t]:threads){
        if(overlaps(addr,bytes,pcr,pcr_size) || overlaps(addr,bytes,t.object,thread_size) ||
           overlaps(addr,bytes,t.tls,slots*4))return true;
    }
    return false;
}
bool busy(const Thread& t){
    auto* k=view(t.object,thread_size);
    return t.held || t.waiting || !k || native(k+0xb0);
}

enum class TlsOp { Allocate, Free, Get, Set };
U tlsOperation(PPCContext& ctx,B* base,TlsOp op){
    std::lock_guard lock(gate);
    Thread* thread=current(ctx,base);
    auto* proc=view(process,process_size);
    auto* local=thread ? view(thread->tls,slots*4) : nullptr;
    if(!proc || !local)return op==TlsOp::Allocate ? invalid_slot : 0;
    auto* bitmap=proc+0x30;
    if(op==TlsOp::Allocate){
        for(U word=0;word<8;++word){
            auto* p=bitmap+word*4;
            const U available=read(p);
            if(!available)continue;
            U bit=std::countl_zero(available);
            U slot=word*32+bit;
            if(slot>=slots)return invalid_slot;
            write(p,available & ~(0x80000000u>>bit));
            write(local+slot*4,0);
            return slot;
        }
        return invalid_slot;
    }
    U slot=ctx.r3.u32;
    if(slot>=slots)return 0;
    auto* word=bitmap+4*(slot/32);
    const U available=read(word), mask=0x80000000u>>(slot%32);
    if(available & mask)return 0;
    if(op==TlsOp::Get)return read(local+slot*4);
    if(op==TlsOp::Set){write(local+slot*4,ctx.r4.u32);return 1;}
    // Validate first, then clear every registered thread's value before
    // releasing the slot to keep reused TLS indices from leaking values.
    for(const auto& entry:threads)if(!view(entry.second.tls,4*slots))return 0;
    for(const auto& entry:threads)write(view(entry.second.tls,4*slots)+4*slot,0);
    write(word,available|mask);
    return 1;
}
bool initialize(B* base,U addr,U spin){
    std::lock_guard lock(gate);
    auto* cs=view(addr,cs_size);
    if(!ready(base) || !cs || sections.contains(guestmem::Offset(addr)))return false;
    std::memset(cs,0,cs_size);
    cs[0]=1; // EventSynchronizationObject
    cs[1]=B((std::min<U>(spin,255*256)+255)>>8);
    native(cs+0x10,0xffffffffu);
    return true;
}
void publish(B* cs,const Section& s){
    // v0.10.1's atomically accessed lock counter is host-native. The
    // recursion count and owner are ordinary big-endian guest fields.
    native(cs+0x10,s.depth+s.waiters-1);
    write(cs+0x14,s.depth);
    write(cs+0x18,s.owner);
}
bool enter(PPCContext& ctx,B* base,bool may_wait){
    std::unique_lock lock(gate);
    auto* t=current(ctx,base);
    const U addr=ctx.r3.u32;
    auto* cs=view(addr,cs_size);
    if(!t || !cs || t->waiting)return false;
    auto key=guestmem::Offset(addr);
    auto pos=sections.find(key);
    if(pos==sections.end()){
        // Statically initialized guest sections also use the -1 sentinel.
        if(native(cs+0x10)!=0xffffffffu || read(cs+0x14) || read(cs+0x18))return false;
        pos=sections.try_emplace(key).first;
    }
    auto& s=pos->second;
    if(s.depth+s.waiters>=0x7fffffffu)return false;
    if(s.owner && s.owner!=t->object){
        if(!may_wait)return false;
        t->waiting=true;
        ++s.waiters;
        publish(cs,s);
        try{
            while(s.owner){
                if(parallelGuest){
                    if(parallelCheck)parallelCheck();
                    gate.waitSlice(lock);
                    continue;
                }
                if(!workerHooks.waitUnlock){gate.wait(lock);continue;}
                lock.unlock();
                try{workerHooks.waitUnlock(ctx.r13.u32,&s.owner);}
                catch(...){lock.lock();throw;}
                lock.lock();
            }
        }catch(...){
            t->waiting=false;
            --s.waiters;
            publish(cs,s);
            if(!s.owner && !s.waiters)sections.erase(pos);
            throw;
        }
        --s.waiters;
        t->waiting=false;
    }
    if(!s.depth)++t->held;
    s.owner=t->object;
    ++s.depth;
    publish(cs,s);
    return true;
}
void leave(PPCContext& ctx,B* base){
    std::lock_guard lock(gate);
    auto* t=current(ctx,base);
    const U addr=ctx.r3.u32;
    auto* cs=view(addr,cs_size);
    auto pos=sections.find(guestmem::Offset(addr));
    if(!t || !cs || pos==sections.end() || pos->second.owner!=t->object)
        throw std::runtime_error("Critical section release without ownership");
    auto& s=pos->second;
    if(!--s.depth){
        s.owner=0;
        --t->held;
    }
    publish(cs,s);
    if(!s.depth){
        if(s.waiters)gate.notify();
        else sections.erase(pos);
    }
}
void criticalRegion(PPCContext& ctx,B* base,bool entering){
    std::lock_guard lock(gate);
    auto* t=current(ctx,base);
    if(!t)throw std::runtime_error("No guest thread bound to the critical region");
    auto* p=view(t->object,thread_size)+0xb0;
    const U count=native(p);
    if((entering && count==0x80000000u) || (!entering && !count))
        throw std::runtime_error("Invalid critical region nesting");
    native(p,entering ? count-1 : count+1);
}
}

bool BindSync(guestmem::Arena& arena,U proc,U capacity){
    std::lock_guard lock(gate);
    if(memory || !capacity || capacity>256 || (proc&3))return false;
    auto* p=arena.Translate(proc,process_size);
    if(!p)return false;
    slots=capacity;
    process=proc;
    memory=&arena;
    p[0x2c]=B(4*slots>>8);p[0x2d]=B(4*slots);
    for(U i=0;i<8;++i){
        const auto n=slots>32*i ? std::min<U>(slots-32*i,32) : 0;
        write(p+0x30+4*i,n ? ~0u<<(32-n) : 0);
    }
    return true;
}
bool RegisterSyncThread(U pcr,U object,U tls){
    std::lock_guard lock(gate);
    auto* p=view(pcr,pcr_size);
    auto* k=view(object,thread_size);
    auto* data=view(tls,4*slots);
    if(!p || !k || !data || reserved(pcr,pcr_size) || reserved(object,thread_size) ||
       reserved(tls,4*slots) || overlaps(pcr,pcr_size,object,thread_size) ||
       overlaps(pcr,pcr_size,tls,4*slots) || overlaps(object,thread_size,tls,4*slots))return false;
    if(!threads.emplace(pcr,Thread{object,tls}).second)return false;
    write(p+0x100,object);
    write(k+0x68,tls);
    write(k+0x84,process);
    native(k+0xb0,0);
    std::memset(data,0,4*slots);
    return true;
}
bool UnregisterSyncThread(U pcr){
    std::lock_guard lock(gate);
    auto pos=threads.find(pcr);
    if(pos==threads.end() || busy(pos->second))return false;
    threads.erase(pos);
    return true;
}
bool UnbindSync(){
    std::lock_guard lock(gate);
    if(!sections.empty())return false;
    for(const auto& entry:threads)if(busy(entry.second))return false;
    threads.clear();
    memory=nullptr;process=slots=0;
    return true;
}
void DiscardStoppedThreads(){
    std::lock_guard lock(gate);
    threads.clear();sections.clear();
    memory=nullptr;process=slots=0;
}
bool DiscardStartupSync(U pcr){
    std::lock_guard lock(gate);
    if(threads.size()>1 || (!threads.empty() && !threads.contains(pcr))) return false;
    for(const auto& [_,section]:sections)if(section.waiters)return false;
    sections.clear();
    threads.clear();
    memory=nullptr;process=slots=0;
    return true;
}

// Void imports leave the caller's r3 unchanged. Invalid operations without a
// guest error return stop execution instead of allowing an unlocked access.
REX_EXTERN(__imp__RtlInitializeCriticalSection){
    if(!initialize(base,ctx.r3.u32,0))throw std::runtime_error("Invalid critical section");
}
REX_EXTERN(__imp__RtlInitializeCriticalSectionAndSpinCount){
    ctx.r3.u64=initialize(base,ctx.r3.u32,ctx.r4.u32)?0:invalid_parameter;
}
REX_EXTERN(__imp__RtlEnterCriticalSection){
    if(!enter(ctx,base,true))throw std::runtime_error("Invalid critical section entry");
}
REX_EXTERN(__imp__RtlTryEnterCriticalSection){ctx.r3.u64=enter(ctx,base,false)?1:0;}
REX_EXTERN(__imp__RtlLeaveCriticalSection){leave(ctx,base);}
REX_EXTERN(__imp__KeEnterCriticalRegion){criticalRegion(ctx,base,true);}
REX_EXTERN(__imp__KeLeaveCriticalRegion){criticalRegion(ctx,base,false);}
REX_EXTERN(__imp__KeTlsAlloc){ctx.r3.u64=tlsOperation(ctx,base,TlsOp::Allocate);}
REX_EXTERN(__imp__KeTlsFree){ctx.r3.u64=tlsOperation(ctx,base,TlsOp::Free);}
REX_EXTERN(__imp__KeTlsGetValue){ctx.r3.u64=tlsOperation(ctx,base,TlsOp::Get);}
REX_EXTERN(__imp__KeTlsSetValue){ctx.r3.u64=tlsOperation(ctx,base,TlsOp::Set);}
} // namespace band3::nx2
