// SPDX-License-Identifier: GPL-2.0-only
// X_DISPATCH_HEADER layout and PowerPC argument order follow ReXGlue
// 0.10.1 xobject.h, xevent.cpp and xboxkrnl_threading.cpp. These waits
// cooperate with a single host worker. No native handles are stored in
// guest memory and the title's inline wait-list pointers remain intact.
#include "ke_events.h"
#include "worker_hooks.h"
#include "../image/xex.h"
#include <rex/ppc/context.h>
#include <array>
#include <bit>
#include <chrono>
#include <cstring>
#include <algorithm>
#include <list>
#include <mutex>
#include <stdexcept>
#ifdef __SWITCH2__
#include <rex/chrono/clock.h>
#include <switch.h>
#else
#include <condition_variable>
#include <thread>
#endif

namespace band3::nx2 {
namespace {
using B=std::uint8_t;
using U=std::uint32_t;
using T=std::uint64_t;
constexpr U success=0,timeout=0x102,pending=0x103,failed=0xc0000001,
            invalid=0xc000000d,unsupported=0xc00000bb;
constexpr U maxObjects=64;
constexpr T forever=UINT64_MAX;
guestmem::Arena* memory=nullptr;
KeEventPump pump=nullptr;
T epoch=0;

// Guards the wait list and each test-and-clear of an event. The title's
// cooperative waits never hold it while another guest worker runs.
#ifdef __SWITCH2__
struct Gate {
    Mutex mutex;
    CondVar changed;
    Gate(){mutexInit(&mutex);condvarInit(&changed);}
    void lock(){mutexLock(&mutex);}
    void unlock(){mutexUnlock(&mutex);}
    void wait(std::unique_lock<Gate>&,T ns){condvarWaitTimeout(&changed,&mutex,ns);}
    void notify(){condvarWakeAll(&changed);}
} gate;
#else
struct Gate : std::mutex {
    std::condition_variable_any changed;
    void wait(std::unique_lock<Gate>& lock,T ns){changed.wait_for(lock,std::chrono::nanoseconds(ns));}
    void notify(){changed.notify_all();}
} gate;
#endif

#ifdef __SWITCH2__
T nowNs(){return armTicksToNs(armGetSystemTick());}
T fileTime(){return rex::chrono::Clock::QueryGuestSystemTime();}
void pauseNs(T ns){svcSleepThread(static_cast<s64>(ns));}
#else
T nowNs(){
    using namespace std::chrono;
    return duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
}
T fileTime(){
    using namespace std::chrono;
    return 116444736000000000ULL+
        duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count()/100;
}
void pauseNs(T ns){std::this_thread::sleep_for(std::chrono::nanoseconds(ns));}
#endif

template<class V> V read(const B* p){
    V value;
    std::memcpy(&value,p,sizeof value);
    if constexpr(std::endian::native==std::endian::little)value=std::byteswap(value);
    return value;
}
void write(B* p,U value){
    if constexpr(std::endian::native==std::endian::little)value=std::byteswap(value);
    std::memcpy(p,&value,4);
}
bool bound(B* base){return memory && base && memory->Base()==base;}
B* bytes(U at,U count){
    if(!memory || (at&3))return nullptr;
    const auto offset=guestmem::Offset(at);
    constexpr std::size_t table=image::kImageBase+image::kImageSize;
    constexpr std::size_t end=table+(image::kCodeSize+65536ull)*2;
    if(offset<end && offset+count>table)return nullptr;
    return memory->Translate(at,count);
}
B* event(U at){
    auto* p=bytes(at,16);
    // Only EventNotificationObject and EventSynchronizationObject belong
    // here. A process, semaphore or timer has different signal semantics.
    if(!p || p[0]>1 || read<U>(p+4)>1)return nullptr;
    const auto offset=guestmem::Offset(at);
    if((offset<image::kImageBase+0xc60000 && offset+16>image::kImageBase) ||
       (offset<image::kImageBase+image::kImageSize && offset+16>image::kImageBase+0xe60000))
        return nullptr;
    return p;
}

struct Wait {
    U pcr,count;
    bool any;
    std::array<U,maxObjects> addresses{};
    U status=pending;
    bool parallel=false;
    // First validate the entire set. WaitAll consumes nothing until every
    // member is signaled. WaitAny always chooses the lowest ready index.
    U tryAcquire() const{
        std::array<B*,maxObjects> headers;
        U first=count;
        bool all=true;
        for(U i=0;i<count;++i){
            auto* p=event(addresses[i]);
            if(!p)return invalid;
            headers[i]=p;
            if(!read<U>(p+4))all=false;
            else if(first==count)first=i;
        }
        if(any ? first==count : !all)return pending;
        for(U i=0;i<count;++i)
            if((!any || i==first) && headers[i][0]==1)write(headers[i]+4,0);
        return any?first:success;
    }
};
std::list<Wait> parked;

// Assign a signal as soon as it is issued. A later reset or another poll
// cannot steal a wake. Synchronization events only release one waiter.
// Caller holds gate.
void settle(){
    bool wake=false;
    for(auto& w:parked){
        if(w.status!=pending)continue;
        w.status=w.tryAcquire();
        wake|=w.parallel && w.status!=pending;
    }
    if(wake)gate.notify();
}
struct Ticket {
    std::list<Wait>::iterator it;
    T generation=epoch;
    ~Ticket(){if(generation==epoch)parked.erase(it);}
};
U wait(B* base,Wait& request,U mode,U alertable,U timeoutPtr){
    if(!bound(base) || mode>1)return invalid;
    if(alertable)return unsupported;
    T budget=forever;
    if(timeoutPtr){
        auto* p=bytes(timeoutPtr,8);
        if(!p)return invalid;
        auto ticks=read<T>(p);
        if(ticks>>63)ticks=0-ticks; // negative relative interval in 100 ns units
        else if(ticks){
            const auto now=fileTime();
            if(!now)return failed;
            ticks=ticks>now?ticks-now:0;
        }
        budget=ticks>(forever-1)/100?forever-1:ticks*100;
    }
    const T start=nowNs();
    std::unique_lock lock(gate);
    settle();
    if(auto status=request.tryAcquire();status!=pending)return status;
    if(!budget)return timeout;
    if(!pump){
        // No other guest can signal until this function returns. Preserve
        // real short timeouts but do not hang or synthesize a wake.
        if(budget>5'000'000'000ULL)return unsupported;
        T elapsed=0;
        lock.unlock();
        do{pauseNs(budget-elapsed);elapsed=nowNs()-start;}while(elapsed<budget);
        return timeout;
    }
    for(const auto& w:parked)if(w.pcr==request.pcr)return invalid;
    Ticket slot{parked.insert(parked.end(),request)};
    slot.it->parallel=parallelGuest;
    for(;;){
        const T elapsed=nowNs()-start;
        if(budget!=forever && elapsed>=budget)return timeout;
        if(parallelGuest){
            // A real thread. Signals arrive through settle(). The slice also
            // catches an event the title set with an inline store.
            if(parallelCheck)parallelCheck();
            gate.wait(lock,std::min(budget==forever?forever:budget-elapsed,parallelSlice));
            if(epoch!=slot.generation || !bound(base))return failed;
            settle();
            if(slot.it->status!=pending)return slot.it->status;
            continue;
        }
        if(!pump)return unsupported;
        // No locks, transient guest pointers or host thread waits survive
        // across this call. The scheduler may enter these services again.
        struct Unlock{
            std::unique_lock<Gate>& lock;
            explicit Unlock(std::unique_lock<Gate>& l):lock(l){lock.unlock();}
            ~Unlock(){lock.lock();}
        };
        const bool resumed=[&]{
            Unlock released(lock);
            return pump(request.pcr,request.addresses[0],budget==forever?forever:budget-elapsed);
        }();
        if(epoch!=slot.generation || !bound(base))return failed;
        settle();
        if(slot.it->status!=pending)return slot.it->status;
        if(!resumed)return budget==forever?unsupported:timeout;
    }
}
U multiple(PPCContext& ctx,B* base){
    const U count=ctx.r3.u32,type=ctx.r5.u32;
    if(!bound(base) || !count || count>maxObjects || type>1)return invalid;
    auto* table=bytes(ctx.r4.u32,count*4);
    if(!table)return invalid;
    Wait request{ctx.r13.u32,count,type==1};
    for(U i=0;i<count;++i){
        const U addr=read<U>(table+i*4);
        for(U j=0;j<i;++j)
            if(guestmem::Offset(addr)==guestmem::Offset(request.addresses[j]))return invalid;
        request.addresses[i]=addr;
    }
    // r10 is caller-provided scratch for wait blocks. The cooperative
    // implementation holds its own records, so it leaves this area alone.
    return wait(base,request,ctx.r7.u32,ctx.r8.u32,ctx.r9.u32);
}
} // namespace

bool BindKeEvents(guestmem::Arena& arena){
    if(memory || !arena.Base())return false;
    memory=&arena;
    return true;
}
void UnbindKeEvents(){
    std::lock_guard lock(gate);
    ++epoch;
    pump=nullptr;
    parked.clear();
    memory=nullptr;
}
void SetKeEventPump(KeEventPump fn){pump=fn;}
bool KeWaitScan::ready(U pcr){
    std::lock_guard lock(gate);
    if(!settled){settle();settled=true;}
    for(const auto& w:parked)if(w.pcr==pcr)return w.status!=pending;
    return false;
}
bool KeWaitReady(U pcr){return KeWaitScan{}.ready(pcr);}
bool KeEventSignaled(U address){
    auto* p=event(address);
    if(!p)throw std::runtime_error("Invalid kernel event query");
    return read<U>(p+4)!=0;
}
bool SignalKeEvent(U address,bool set){
    auto* p=event(address);
    if(!p)throw std::runtime_error("Invalid kernel event signal");
    std::lock_guard lock(gate);
    const bool prior=read<U>(p+4)!=0;
    write(p+4,set?1:0);
    if(set)settle();
    return prior;
}
REX_EXTERN(__imp__KeSetEvent){
    if(!bound(base))throw std::runtime_error("Kernel event outside guest");
    // No thread switch occurs between a set and the next explicit wait.
    // A native dispatcher's priority increment does not apply here.
    ctx.r3.u64=SignalKeEvent(ctx.r3.u32);
}
REX_EXTERN(__imp__KeResetEvent){
    if(!bound(base))throw std::runtime_error("Kernel event outside guest");
    ctx.r3.u64=SignalKeEvent(ctx.r3.u32,false);
}
REX_EXTERN(__imp__KeWaitForSingleObject){
    Wait request{ctx.r13.u32,1,true,{ctx.r3.u32}};
    ctx.r3.u64=wait(base,request,ctx.r5.u32,ctx.r6.u32,ctx.r7.u32);
}
REX_EXTERN(__imp__KeWaitForMultipleObjects){
    ctx.r3.u64=multiple(ctx,base);
}
} // namespace band3::nx2
