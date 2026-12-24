// SPDX-License-Identifier: GPL-2.0-only
// Event imports for the single-process startup runtime. ABI follows
// ReXGlue 0.10.1 xboxkrnl_threading.cpp, with no desktop object table.
#include "events.h"
#include "worker_hooks.h"
#include <rex/ppc/context.h>
#include <algorithm>
#include <bit>
#include <array>
#include <chrono>
#include <cstring>
#include <list>
#include <map>
#include <mutex>
#ifdef __SWITCH2__
#include <rex/chrono/clock.h>
#include <switch.h>
#else
#include <condition_variable>
#endif

namespace band3::nx2 {
namespace {
using U=std::uint32_t;
using T=std::uint64_t;
using B=std::uint8_t;
constexpr U success=0,timeout=0x102,pending=0x103,failed=0xc0000001,
            bad_handle=0xc0000008,bad_parameter=0xc000000d,
            no_memory=0xc0000017,unsupported=0xc00000bb;
constexpr T max_wait_ticks=5*10'000'000; // 100 ns units
constexpr U first_handle=0x5b000001,last_handle=0x5bffffff;
constexpr std::size_t max_events=4096;

#ifdef __SWITCH2__
struct Gate {
    Mutex mutex;
    CondVar changed;
    Gate(){mutexInit(&mutex);condvarInit(&changed);}
    void lock(){mutexLock(&mutex);}
    void unlock(){mutexUnlock(&mutex);}
    bool wait(std::unique_lock<Gate>&,T ns){
        const auto rc=condvarWaitTimeout(&changed,&mutex,ns);
        return R_SUCCEEDED(rc) || rc==0xea01;
    }
    void notify(){condvarWakeAll(&changed);}
} gate;
T nowNs(){return armTicksToNs(armGetSystemTick());}
T fileTime(){return rex::chrono::Clock::QueryGuestSystemTime();}
#else
struct Gate : std::mutex {
    std::condition_variable_any changed;
    bool wait(std::unique_lock<Gate>& lock,T ns){
        changed.wait_for(lock,std::chrono::nanoseconds(ns));
        return true;
    }
    void notify(){changed.notify_all();}
} gate;
T nowNs(){
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}
T fileTime(){
    using namespace std::chrono;
    return 116444736000000000ULL+
        duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count()/100;
}
#endif

struct Event {
    bool manual,signaled;
    U extra=0,maximum=0;
    bool mutant=false,abandoned=false;
    U owner=0,depth=0;
    bool timer=false;
    T deadline=0,period=0;
};
struct Waiter {U handle,status=pending;const U* handles=nullptr;U count=0;bool any=false;U pcr=0;};
guestmem::Arena* memory=nullptr;
std::map<U,Event> events;
std::list<Waiter> waiters;
U next_handle=first_handle;

template<class Value> Value read(const B* p){
    Value value;
    std::memcpy(&value,p,sizeof value);
    if constexpr(std::endian::native==std::endian::little)return std::byteswap(value);
    return value;
}
void write(B* p,U value){
    if constexpr(std::endian::native==std::endian::little)value=std::byteswap(value);
    std::memcpy(p,&value,sizeof value);
}
bool tryConsume(Event& event,bool consume,U pcr){
    if(event.mutant){
        if((event.depth && event.owner!=pcr) || event.depth==0x7fffffff)return false;
        if(consume){event.owner=pcr;++event.depth;event.abandoned=false;}
        return true;
    }
    if(event.maximum){
        if(!event.extra)return false;
        if(consume)--event.extra;
        return true;
    }
    if(!event.signaled)return false;
    if(consume && !event.manual)event.signaled=false;
    return true;
}
bool ready(B* base){return memory && base && memory->Base()==base;}
T refreshTimers();
#include "multiwait.inc"

// Assign the signal under the lock. A subsequent clear or a polling thread
// must not steal a wake already given to a blocked thread.
bool wake(U handle,U status,bool all){
    bool released=false;
    for(auto& w:waiters){
        if(!releaseWaiter(w,handle,status))continue;
        released=true;
        if(!all)break;
    }
    if(released)gate.notify();
    return released;
}
// Caller holds gate. Periodic notifications coalesce. Missed periods do
// not trigger a burst of callbacks after a long archive read.
T refreshTimers(){
    T now=nowNs(),next=UINT64_MAX;
    for(auto& [handle,e]:events){
        if(!e.timer || !e.deadline)continue;
        if(now>=e.deadline){
            if(!e.signaled){
                const bool released=wake(handle,success,e.manual);
                e.signaled=e.manual || !released;
            }
            if(!e.period){e.deadline=0;continue;}
            e.deadline+=((now-e.deadline)/e.period+1)*e.period;
        }
        next=std::min(next,e.deadline-now);
    }
    return next;
}
// Caller holds gate. Service-backed listeners share the same handle table
// and event semantics without borrowing a writable scratch word in the title.
U allocateEvent(bool manual,bool signaled){
    if(events.size()>=max_events)return 0;
    while(events.contains(next_handle))
        next_handle=next_handle==last_handle?first_handle:next_handle+1;
    const U handle=next_handle;
    try {events.emplace(handle,Event{manual,signaled});}
    catch(const std::bad_alloc&){return 0;}
    next_handle=handle==last_handle?first_handle:handle+1;
    return handle;
}
} // namespace

U CreateManualEvent(guestmem::Arena& arena,bool initial){
    std::lock_guard lock(gate);
    return memory==&arena && arena.Base()?allocateEvent(true,initial):0;
}

namespace {
U create(B* base,U output,U attributes,U type,U state,U maximum=0,bool mutant=false,U pcr=0,bool timer=false){
    std::lock_guard lock(gate);
    if(!ready(base) || type>1)return bad_parameter;
    auto* target=memory->Translate(output,4);
    if(!target)return bad_parameter;
    if(attributes){
        // X_OBJECT_ATTRIBUTES is root, ANSI_STRING*, flags. Never silently
        // substitute a new anonymous event for an existing named event.
        auto* attr=memory->Translate(attributes,12);
        if(!attr)return bad_parameter;
        if(read<U>(attr) || (read<U>(attr+8)&~0x40u))return unsupported;
        if(auto addr=read<U>(attr+4)){
            auto* name=memory->Translate(addr,8);
            if(!name)return bad_parameter;
            if(read<std::uint16_t>(name))return unsupported;
        }
    }
    const U handle=allocateEvent(type==0,state!=0);
    if(!handle)return no_memory;
    if(maximum)events.at(handle)=Event{false,false,state,maximum};
    if(timer)events.at(handle).timer=true;
    if(mutant)events.at(handle)=Event{false,false,0,0,true,false,pcr,state?1u:0u};
    write(target,handle);
    return success;
}
U change(B* base,U handle,U previous,bool set){
    std::lock_guard lock(gate);
    if(!ready(base))return bad_parameter;
    auto it=events.find(handle);
    if(it==events.end())return bad_handle;
    auto& event=it->second;
    if(event.maximum || event.mutant || event.timer)return bad_handle;
    if(previous){
        auto* target=memory->Translate(previous,4);
        if(!target)return bad_parameter;
        write(target,event.signaled?1:0);
    }
    if(!set)event.signaled=false;
    else {
        const bool released=wake(handle,success,event.manual);
        event.signaled=event.manual || !released;
    }
    return success;
}
U release(B* base,U handle,U amount,U previous){
    std::lock_guard lock(gate);
    if(!ready(base) || !amount || amount>0x7fffffff)return bad_parameter;
    auto it=events.find(handle);
    if(it==events.end() || !it->second.maximum)return bad_handle;
    auto& event=it->second;
    if(amount>event.maximum-event.extra)return 0xc000012b;
    if(previous){
        auto* dst=memory->Translate(previous,4);
        if(!dst)return bad_parameter;
        write(dst,event.extra);
    }
    while(amount && wake(handle,success,false))--amount;
    event.extra+=amount;
    return success;
}
U waitForEvent(B* base,U handle,U mode,U alertable,U timeout_ptr,U pcr){
    std::unique_lock lock(gate);
    if(!ready(base) || mode>1)return bad_parameter;
    auto it=events.find(handle);
    if(it==events.end())return bad_handle;
    if(alertable)return unsupported; // No guest APC delivery.
    T ticks=0;
    if(timeout_ptr){
        auto* p=memory->Translate(timeout_ptr,8);
        if(!p)return bad_parameter;
        ticks=read<T>(p);
    }
    if(it->second.timer)refreshTimers();
    bool abandoned=it->second.abandoned;
    if(tryConsume(it->second,true,pcr))return abandoned?0x80:success;
    // Kernel timeouts are negative relative intervals, positive absolute
    // guest FILETIMEs, or zero for a poll. Use unsigned magnitude for MIN.
    if(!timeout_ptr && !workerHooks.waitHandle)return unsupported;
    if(ticks>>63)ticks=0-ticks;
    else if(ticks){
        const auto now=fileTime();
        if(!now)return failed;
        ticks=ticks>now?ticks-now:0;
    }
    if(timeout_ptr && !ticks)return timeout;
    // Keep long finite waits explicit in the development runtime.
    if(ticks>max_wait_ticks)return unsupported;
    const T start=nowNs(),budget=timeout_ptr?ticks*100:UINT64_MAX;
    try {waiters.push_back({handle,pending,nullptr,0,false,pcr});}
    catch(const std::bad_alloc&){return no_memory;}
    const auto waiter=std::prev(waiters.end());
    try {
        while(waiter->status==pending){
            const T next=refreshTimers();
            if(waiter->status!=pending)break;
            const T elapsed=nowNs()-start;
            if(elapsed>=budget){waiter->status=timeout;break;}
            if(parallelGuest){
                if(parallelCheck)parallelCheck();
                if(!gate.wait(lock,std::min({next,budget-elapsed,parallelSlice}))){waiter->status=failed;break;}
            }else if(workerHooks.waitHandle){
                lock.unlock();
                try{workerHooks.waitHandle(pcr,&waiter->status,budget-elapsed);}
                catch(...){lock.lock();throw;}
                lock.lock();
            }else if(!gate.wait(lock,std::min(next,budget-elapsed))){waiter->status=failed;break;}
        }
    } catch(...){waiters.erase(waiter);throw;}
    const U status=waiter->status;
    waiters.erase(waiter);
    return status;
}
} // namespace

bool BindEvents(guestmem::Arena& arena){
    std::lock_guard lock(gate);
    if(memory || !arena.Base())return false;
    memory=&arena;
    return true;
}
bool UnbindEvents(){
    std::lock_guard lock(gate);
    if(!waiters.empty())return false;
    events.clear();
    memory=nullptr;
    return true;
}
bool CloseEventHandle(U handle){
    std::lock_guard lock(gate);
    if(!events.erase(handle))return false;
    wake(handle,bad_handle,true);
    return true;
}
bool SetReadEvent(guestmem::Arena& arena,U handle,bool signaled){
    return change(arena.Base(),handle,0,signaled)==success;
}
void PumpEventTimers(){
    std::lock_guard lock(gate);
    refreshTimers();
}
REX_EXTERN(__imp__NtCreateTimer){
    ctx.r3.u64=create(base,ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,0,0,false,0,true);
}
REX_EXTERN(__imp__NtSetTimerEx){
    std::lock_guard lock(gate);
    auto it=events.find(ctx.r3.u32);
    if(!ready(base) || it==events.end() || !it->second.timer){ctx.r3.u64=bad_handle;return;}
    if(ctx.r5.u32 || ctx.r8.u32){ctx.r3.u64=unsupported;return;} // APC and wake from sleep
    auto* due=memory->Translate(ctx.r4.u32,8);
    if(!due || ctx.r6.u32!=1 || ctx.r10.u32 || ctx.r9.s32<0){ctx.r3.u64=bad_parameter;return;}
    T ticks=read<T>(due),now=nowNs();
    if(ticks>>63)ticks=0-ticks;
    else{T utc=fileTime();ticks=ticks>utc?ticks-utc:0;}
    if(ticks>(UINT64_MAX-now)/100){ctx.r3.u64=bad_parameter;return;}
    auto& timer=it->second;
    timer.signaled=false;
    timer.deadline=now+ticks*100;
    timer.period=static_cast<T>(ctx.r9.u32)*1000000;
    refreshTimers();
    gate.notify();
    ctx.r3.u64=success;
}
REX_EXTERN(__imp__NtCancelTimer){
    std::lock_guard lock(gate);
    auto it=events.find(ctx.r3.u32);
    if(!ready(base) || it==events.end() || !it->second.timer){ctx.r3.u64=bad_handle;return;}
    refreshTimers();
    auto& timer=it->second;
    if(ctx.r4.u32){
        auto* state=memory->Translate(ctx.r4.u32,4);
        if(!state){ctx.r3.u64=bad_parameter;return;}
        write(state,timer.signaled?1:0);
    }
    timer.deadline=timer.period=0;
    ctx.r3.u64=success;
}
// Ownership follows the guest PCR, even when a callback uses the same host
// thread. Transfer ownership under the gate before waking the selected waiter.
void AbandonMutants(U pcr){
    std::lock_guard lock(gate);
    for(auto& [h,event]:events){
        if(!event.mutant || !event.depth || event.owner!=pcr)continue;
        event.depth=event.owner=0;
        event.abandoned=true;
        wake(h,success,false);
    }
}
REX_EXTERN(__imp__NtCreateMutant){
    ctx.r3.u64=create(base,ctx.r3.u32,ctx.r4.u32,1,ctx.r5.u32,0,true,ctx.r13.u32);
}
REX_EXTERN(__imp__NtReleaseMutant){
    std::lock_guard lock(gate);
    U h=ctx.r3.u32;
    auto it=events.find(h);
    if(!ready(base) || ctx.r4.u32){ctx.r3.u64=bad_parameter;return;}
    if(it==events.end() || !it->second.mutant){ctx.r3.u64=bad_handle;return;}
    auto& e=it->second;
    if(!e.depth || e.owner!=ctx.r13.u32){ctx.r3.u64=0xc0000046;return;}
    if(!--e.depth){e.owner=0;wake(h,success,false);}
    ctx.r3.u64=success;
}
// Winsock event objects are ordinary manual-reset events. The local
// dispatcher needs these even when there is no network device.
namespace {
B* lastSocketError(PPCContext& ctx,B* base){
    if(!ready(base))return nullptr;
    auto* p=memory->Translate(ctx.r13.u32,0x104);
    if(!p)return nullptr;
    auto* thread=memory->Translate(read<U>(p+0x100),0x164);
    return thread?thread+0x160:nullptr;
}
void socketError(PPCContext& ctx,B* base,U code){
    if(auto* p=lastSocketError(ctx,base))write(p,code);
}
}
REX_EXTERN(__imp__NetDll_WSACreateEvent){
    U h=ready(base)?CreateManualEvent(*memory,false):0;
    if(!h)socketError(ctx,base,8);
    ctx.r3.u64=h;
}
REX_EXTERN(__imp__NetDll_WSACloseEvent){
    const bool ok=ready(base) && CloseEventHandle(ctx.r3.u32);
    if(!ok)socketError(ctx,base,6);
    ctx.r3.u64=ok;
}
REX_EXTERN(__imp__NetDll_WSAResetEvent){
    const bool ok=change(base,ctx.r3.u32,0,false)==success;
    if(!ok)socketError(ctx,base,6);
    ctx.r3.u64=ok;
}
REX_EXTERN(__imp__NetDll_WSAWaitForMultipleEvents){
    PPCContext args=ctx;
    args.r8.u64=ctx.r6.u32;
    args.r6.u64=1;
    args.r5.u64=ctx.r5.u32?0:1;
    const U rc=waitForHandles(args,base,true);
    if(rc>=0x80000000u){
        socketError(ctx,base,rc==bad_handle?6:rc==unsupported?10045:87);
        ctx.r3.u64=0xffffffffu;
    }else ctx.r3.u64=rc;
}
REX_EXTERN(__imp__NetDll_WSAGetLastError){
    auto* p=lastSocketError(ctx,base);
    ctx.r3.u64=p?read<U>(p):10093;
}
REX_EXTERN(__imp__NetDll_socket){
    // WSAStartup reported that no provider is available.
    socketError(ctx,base,10093);
    ctx.r3.u64=0xffffffffu;
}
REX_EXTERN(__imp__NetDll_WSACleanup){
    socketError(ctx,base,10093);
    ctx.r3.u64=0xffffffffu;
}
REX_EXTERN(__imp__NtCreateEvent){
    ctx.r3.u64=create(base,ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,ctx.r6.u32);
}
REX_EXTERN(__imp__NtCreateSemaphore){
    const auto initial=ctx.r5.u32,maximum=ctx.r6.u32;
    ctx.r3.u64=(!maximum || maximum>0x7fffffffu || initial>maximum)?bad_parameter:
        create(base,ctx.r3.u32,ctx.r4.u32,1,initial,maximum);
}
REX_EXTERN(__imp__NtReleaseSemaphore){
    ctx.r3.u64=release(base,ctx.r3.u32,ctx.r4.u32,ctx.r5.u32);
}
REX_EXTERN(__imp__NtSetEvent){
    ctx.r3.u64=change(base,ctx.r3.u32,ctx.r4.u32,true);
    // The Vorbis reader teardown signals its worker until that worker
    // clears the pending flag. SetEvent saves the caller LR in r12 and
    // leaves it there through this import. Yield AFTER releasing gate,
    // without changing the flag, the event result or unrelated signals.
    if(!ctx.r3.u32 && workerHooks.delay && !parallelGuest && ctx.lr==0x8283d3d4 && ctx.r12.u32==0x82bb44c4)
        workerHooks.delay(ctx.r13.u32,100000);
}
REX_EXTERN(__imp__NtClearEvent){ctx.r3.u64=change(base,ctx.r3.u32,0,false);}
REX_EXTERN(__imp__NtWaitForMultipleObjectsEx){ctx.r3.u64=waitForHandles(ctx,base);}
REX_EXTERN(__imp__NtWaitForSingleObjectEx){
    ctx.r3.u64=waitForEvent(base,ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,ctx.r6.u32,ctx.r13.u32);
}
} // namespace band3::nx2
