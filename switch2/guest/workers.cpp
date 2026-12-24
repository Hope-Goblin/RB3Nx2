// SPDX-License-Identifier: GPL-2.0-only
// Cooperative title threads for the folded memory runtime. The guest ABI
// follows ReXGlue 0.10.1 xthread.h and xboxkrnl_threading.cpp. Each worker
// owns a native stack. Auto-reset gates pass exclusive ownership of guest
// state across calls, including when a PowerPC wait is several calls deep.
#include "workers.h"
#include "worker_hooks.h"
#include "wait_stats.h"
#include "ke_events.h"
#include "events.h"
#include "sync.h"
#include "../guestmem/exports.h"
#include "../image/metadata.h"
#include "../startup_log.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <map>
#include <mutex>
#include <stdexcept>
#ifdef __SWITCH2__
#include <switch.h>
#else
#include <semaphore>
#include <thread>
#endif
namespace band3::nx2 {
namespace {
using U=uint32_t;
using T=uint64_t;
using B=uint8_t;
constexpr U invalid=0xc000000d,badHandle=0xc0000008,noMem=0xc0000017;
constexpr U mainPCR=0x70001000,mainObject=0x70002000;
// Lazy slots for startup, loading and UI workers. Avoid the 0x7f address alias.
constexpr U slotStart=0x72000000,stride=0x200000,limit=48;
static_assert(slotStart+stride*limit<=0x7f000000);
constexpr U graphicsEntry=0x8286c520,binkEntry=0x82c57480;
constexpr T forever=UINT64_MAX;
using Clock=std::chrono::steady_clock;
T now(){return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();}
void rest(T ns){
#ifdef __SWITCH2__
    svcSleepThread(ns);
#else
    std::this_thread::sleep_for(std::chrono::nanoseconds(ns));
#endif
}
struct Gate{
#ifdef __SWITCH2__
    UEvent event;
    Gate(){ueventCreate(&event,true);}
    void give(){ueventSignal(&event);}
    void take(){while(R_FAILED(waitSingle(waiterForUEvent(&event),UINT64_MAX))){}}
#else
    std::binary_semaphore event{0};
    void give(){event.release();}
    void take(){event.acquire();}
#endif
};
struct Exit{U status;};
struct Cancel{};
enum class Reason {Run,Kernel,Handle,Lock,Delay,Mixer,Finished};
struct Worker{
    Gate grant,parked;
#ifdef __SWITCH2__
    ::Thread thread{};
#else
    std::thread thread;
#endif
    PPCContext ctx{};
    PPCFunc* entry{};
    U pcr{},object{},id{},handle{},start{},arg{},flags{},stack{},size{},refs{};
    int priority{};
    bool cancel{},suspended{},closed{},didWait{},timedOut{};
    // Runs on its own core beside the title. The scheduler only starts and
    // stops it. Every wait in it blocks natively.
    bool parallel{},started{};
    std::atomic<bool> stop{},failed{};
    Reason reason=Reason::Run;
    T deadline=forever;
    const U* watch{};
    std::exception_ptr failure{};
};
guestmem::Arena* arena=nullptr;
Worker* current=nullptr;
Worker* mixer=nullptr;
thread_local Worker* self=nullptr;   // the parallel worker of this thread
// Handle and object lookups can come from a parallel worker. Never held
// across a switch to another worker.
std::recursive_mutex registry;
constexpr U producerEntry=0x82bf3b60,decoderEntry=0x82bb4088,chunkEntry=0x827caf80;
// These run on other cores: XAudio's producer, the song decoder, both movie
// decoders and the archive decompressor. Between them they use locks, events,
// semaphores and the heap, all of which are safe there.
constexpr bool runsBeside(U start){
    return start==producerEntry || start==decoderEntry || start==binkEntry || start==chunkEntry;
}
bool parallelAllowed=false;
Worker* running(){return self?self:current;}
// Additional thread handles refer to the same Worker with an independent
// close lifetime. Each wait event receives the same final thread status.
std::map<U,Worker*> duplicateThreads;
std::array<std::unique_ptr<Worker>,limit> pool;
U count=0,mainRefs=0;
bool pumping=false,loggedGpuPoll=false,loggedMixPoll=false;
bool (*vblank)()=nullptr;
void write(B* p,U value){value=std::byteswap(value);std::memcpy(p,&value,4);}
B* ptr(U address,U size=4){
    return arena && !(address&3)?guestmem::ServiceBytes(arena->Base(),address,size):nullptr;
}
std::string hex(U a){
    char buf[12];std::snprintf(buf,sizeof buf,"0x%08x",unsigned(a));return buf;
}
Worker* byObject(U object){
    std::lock_guard lock(registry);
    for(auto& w:pool)if(w && w->object==object)return w.get();
    return nullptr;
}
Worker* byHandle(U handle){
    if(handle==0xfffffffe)return running();
    std::lock_guard lock(registry);
    if(auto it=duplicateThreads.find(handle);it!=duplicateThreads.end())return it->second;
    for(auto& w:pool)if(w && !w->closed && w->handle==handle)return w.get();
    return nullptr;
}
bool closeHandle(U handle){
    if(handle==0xfffffffe)return false;
    std::lock_guard lock(registry);
    if(duplicateThreads.erase(handle))return CloseEventHandle(handle);
    auto* w=byHandle(handle);
    if(!w)return false;
    w->closed=true;
    return CloseEventHandle(handle);
}
bool priority(U object,bool change,U requested,U& previous){
    auto* w=byObject(object);
    if(!w)return false;
    previous=U(w->priority);
    if(change){
        w->priority=std::clamp(std::bit_cast<int32_t>(requested),-31,31);
        ptr(object,0xab0)[0x70]=B(std::clamp(w->priority,0,31));
    }
    return true;
}
U affinity(U object,U mask,U previous){
    auto* w=byObject(object);
    if(!w)return badHandle;
    auto* k=ptr(object,0xab0);
    if(previous){
        auto* p=ptr(previous);if(!p)return invalid;
        write(p,1u<<k[0xbf]);
    }
    ptr(w->pcr,0x110)[0x10c]=k[0xbf]=B(std::countr_zero(mask));
    return 0;
}
void workerMain(void* arg){
    auto& w=*static_cast<Worker*>(arg);
    if(w.parallel){self=&w;parallelGuest=true;}
    w.grant.take();
    U status=0;
    try{
        if(w.cancel || w.stop)throw Cancel{};
        w.ctx.fpscr.InitHost();
        w.entry(w.ctx,arena->Base());
        status=w.ctx.r3.u32;
    }catch(const Exit& e){status=e.status;}
     catch(const Cancel&){status=0xc0000120;}
     catch(...){w.failure=std::current_exception();status=0xc0000001;}
    auto* k=ptr(w.object,0xab0);
    write(k+0x140,status);k[0x6c]=4;write(k+4,1);
    AbandonMutants(w.pcr);
    {
        std::lock_guard lock(registry);
        if(!w.closed)SetReadEvent(*arena,w.handle,true);
        for(auto [h,owner]:duplicateThreads)if(owner==&w)SetReadEvent(*arena,h,true);
        w.reason=Reason::Finished;
    }
    if(w.failure)w.failed.store(true,std::memory_order_release);
    w.parked.give();
}
#ifdef __SWITCH2__
// Application cores other than the title's, lowest first. libounce documents
// IDs 0 to 3. The highway redraw worker takes the first one.
struct Cores {
    std::array<int,4> id{};
    unsigned count=0;
    int steps=0;         // lower priorities the application may use, up to two
    explicit Cores(int prio){
        u64 mask=0,levels=0;
        if(R_FAILED(svcGetInfo(&mask,InfoType_CoreMask,CUR_PROCESS_HANDLE,0)))return;
        const auto here=svcGetCurrentProcessorNumber();
        for(unsigned i=0;i<4;++i)if(i!=here && (mask>>i&1))id[count++]=int(i);
        if(R_SUCCEEDED(svcGetInfo(&levels,InfoType_PriorityMask,CUR_PROCESS_HANDLE,0)) &&
           prio<62)while(steps<2 && (levels>>(prio+steps+1)&1))++steps;
    }
};
#endif
bool launch(Worker& w){
#ifdef __SWITCH2__
    int prio=0,core=-2;
    if(R_FAILED(svcGetThreadPriority(&prio,threadGetCurHandle())))return false;
    if(w.parallel){
        const Cores cores(prio);
        // The decoder works in bursts of several milliseconds, so it gets
        // the last core. Mixer and producer share another where possible.
        // Movie halves and decompression fill the time that is left.
        if(!cores.count)w.parallel=false;
        else{
            const bool filler=w.start==binkEntry || w.start==chunkEntry;
            core=w.start==decoderEntry || w.start==chunkEntry || (w.start==binkEntry && !(w.id&1))?
                cores.id[cores.count-1]:cores.id[cores.count>2?1:0];
            // Horizon does not slice time between equal priorities. Let the
            // redraw timer and the device callback in ahead of long blocks.
            if(w.start!=0)prio+=filler?cores.steps:std::min(cores.steps,1);
            startupLog.note("Worker "+std::to_string(w.id)+" runs beside the title on core "+std::to_string(core)+
                " of "+std::to_string(cores.count+1)+", priority "+std::to_string(prio));
        }
    }
    if(R_FAILED(threadCreate(&w.thread,workerMain,&w,nullptr,2*1024*1024,prio,core))){
        if(core==-2)return false;
        w.parallel=false;
        startupLog.note("Worker "+std::to_string(w.id)+" falls back to the title's core");
        if(R_FAILED(svcGetThreadPriority(&prio,threadGetCurHandle())) ||
           R_FAILED(threadCreate(&w.thread,workerMain,&w,nullptr,2*1024*1024,prio,-2)))return false;
    }
    if(R_FAILED(threadStart(&w.thread))){threadClose(&w.thread);return false;}
#else
    try{w.thread=std::thread(workerMain,&w);}catch(...){return false;}
#endif
    return true;
}
void handoff(Worker& w){
    auto* caller=current;
    current=&w;
    const T begin=now();
    w.grant.give();
    w.parked.take();
    current=caller;
    if(!caller){
        auto& spent=waitStats.workers[w.id-2];
        spent.start=w.start;spent.ns+=now()-begin;++spent.turns;
    }
    if(w.failure && !w.cancel){
        startupLog.note("Worker "+std::to_string(w.id)+" stopped at "+hex(w.ctx.lr));
        std::rethrow_exception(w.failure);
    }
}
// A failure in a parallel worker stops the session like any other.
void checkParallel(){
    for(U i=0;i<count;++i){
        auto& w=*pool[i];
        if(!w.parallel || !w.failed.load(std::memory_order_acquire))continue;
        w.failed=false;
        startupLog.note("Worker "+std::to_string(w.id)+" stopped at "+hex(w.ctx.lr));
        std::rethrow_exception(w.failure);
    }
}
void resume(Worker& w){
    if(w.parallel){
        if(!w.started){w.started=true;w.grant.give();}
        return;
    }
    if(current)throw std::runtime_error("Nested title worker dispatch");
    handoff(w);
}
// TU5's XAudio callback signals its producer, then waits on two events
// before submitting each block. Waking the callback alone during a long
// raster pass can leave it parked for the entire pass. Restrict this
// handoff to the producer waiting on that exact request event.
Worker* audioProducer(){
    auto address=mixer->ctx.r31.u32;
    if(!address || address>UINT32_MAX-43)return nullptr;
    auto* request=ptr(address+40);
    if(!request)return nullptr;
    for(auto& w:pool){
        if(!w || w.get()==current || w->parallel || w->suspended || w->start!=producerEntry ||
           w->reason!=Reason::Kernel || w->ctx.lr!=0x82bf3b2c || w->ctx.r3.u32!=3)continue;
        auto* list=ptr(w->ctx.r4.u32,12);
        if(list)for(int i=0;i<3;++i)
            if(!std::memcmp(list+i*4,request,4) && KeWaitReady(w->pcr))return w.get();
    }
    return nullptr;
}
bool loggedPair=false;
void pollMixer(){
    if(!mixer || mixer->parallel || current==mixer || mixer->suspended || (current && current->start==producerEntry))return;
    if(mixer->reason==Reason::Mixer){
        if(now()<mixer->deadline+3'000'000)return;
        mixer->timedOut=true;
        handoff(*mixer);
    }
    // Never manufacture a signal, advance an unrelated wait or recurse
    // through the full scheduler. At most two blocks per checkpoint.
    for(unsigned i=0;i<2 && mixer->reason==Reason::Kernel &&
        mixer->ctx.lr==0x82bf70e8 && mixer->ctx.r3.u32==2;++i){
        if(!KeWaitReady(mixer->pcr)){
            auto* producer=audioProducer();
            if(!producer)return;
            producer->timedOut=false;
            handoff(*producer);
            if(!KeWaitReady(mixer->pcr))return;
            if(!loggedPair){
                loggedPair=true;
                startupLog.note("Audio producer and callback paired during rendering");
            }
        }
        mixer->timedOut=false;
        handoff(*mixer);
    }
}
bool ready(const Worker& w,KeWaitScan& scan){
    switch(w.reason){
    case Reason::Run:return true;
    case Reason::Kernel:return scan.ready(w.pcr);
    case Reason::Handle:return *w.watch!=0x103u;
    case Reason::Lock:return !*w.watch;
    default:return false;
    }
}
bool service(){
    if(!arena || current || pumping)return false;
    struct Guard{Guard(){pumping=true;}~Guard(){pumping=false;}} guard;
    checkParallel();
    PumpEventTimers();
    bool didWork=vblank && vblank();
    std::array<Worker*,limit> order;
    size_t n=0;
    // Build the same stable priority order in fixed storage. Equal
    // priorities, common during gameplay, append in creation order.
    for(U i=0;i<count;++i){
        auto* w=pool[i].get();
        if(w->parallel || w->suspended || w->reason==Reason::Finished)continue;
        size_t j=n++;
        while(j && order[j-1]->priority<w->priority){
            order[j]=order[j-1];
            --j;
        }
        order[j]=w;
    }
    KeWaitScan scan;
    for(size_t i=0;i<n;++i){
        auto& w=*order[i];
        w.timedOut=!ready(w,scan);
        if(w.timedOut && (w.deadline==forever || now()<w.deadline))continue;
        resume(w);didWork=true;
        if(&w!=mixer)pollMixer();
        // Inline writes can also signal a guest event, even when the
        // explicit KeSetEvent import was never called.
        scan={};
    }
    return didWork;
}
bool wait(U pcr,Reason why,const U* status,T ns){
    T start=now(),end=ns>forever-start?forever:start+ns;
    if(self){
        // Kernel objects, handles and locks block in their own services.
        // Only plain sleeps reach this point.
        if(why!=Reason::Delay && why!=Reason::Mixer)throw std::runtime_error("Parallel worker entered the scheduler");
        for(;;){
            if(self->stop)throw Cancel{};
            const auto t=now();
            if(t>=end)return true;
            rest(std::min<T>(end-t,parallelSlice));
        }
    }
    if(current){
        auto& w=*current;
        if(pcr!=w.pcr)throw std::runtime_error("Worker PCR mismatch");
        w.deadline=end;w.watch=status;w.reason=why;
        if(!w.didWait){
            w.didWait=true;
            startupLog.note("Worker "+std::to_string(w.id)+" entered first wait");
        }
        w.parked.give();
        w.grant.take();
        if(w.cancel)throw Cancel{};
        w.reason=Reason::Run;w.watch=nullptr;
        return !w.timedOut;
    }
    if(pcr!=mainPCR)throw std::runtime_error("Unknown waiting context");
    do{
        bool progress=service();
        if(why==Reason::Kernel && KeWaitReady(pcr))return true;
        if(why==Reason::Handle && *status!=0x103u)return true;
        if(why==Reason::Lock && !*status)return true;
        const auto t=now();
        if(t>=end)return false;
        if(t-start>=5'000'000'000ULL)
            throw std::runtime_error("Title wait still blocked after five seconds");
        if(!progress){
            // The owner can be on another core and finish at any moment.
            rest(std::min<T>(why==Reason::Lock?50000:200000,end-t));
            waitStats.sleepNs+=now()-t;++waitStats.sleeps;
        }
    }while(true);
}
U create(PPCContext& c,PPCFunc* internal=nullptr){
    // Allow earlier creators to publish queue metadata before a newly
    // created thread reads it. Start at the next cooperative checkpoint.
    if(self)throw std::runtime_error("Parallel worker tried to create a thread");
    if(count && !current)service();
    auto handle=c.r3.u32,id=c.r5.u32,flags=c.r9.u32;
    const U routine=c.r7.u32,startup=c.r6.u32;
    auto size=c.r4.u32?c.r4.u32:0x40000;
    if((handle && !ptr(handle)) || (id && !ptr(id)) || (id && id==handle))return invalid;
    if(size>stride-0x20000 || count>=limit)return noMem;
    if(flags&~0x3f000081u)throw std::runtime_error("Unsupported thread flags "+hex(flags));
    size=std::max(0x4000u,(size+4095u)&~4095u);
    auto holder=std::make_unique<Worker>();
    auto& w=*holder;
    w.start=routine;w.arg=c.r8.u32;w.flags=flags;
    auto* body=internal?internal:rex::runtime::ResolveIndirectFunction(routine);
    w.entry=startup?rex::runtime::ResolveIndirectFunction(startup):body;
    w.pcr=slotStart+count*stride;
    w.object=w.pcr+0x1000;w.stack=w.pcr+0x20000;w.size=size;w.id=count+2;
    w.suspended=flags&1;
    w.refs=(flags&0x80) && handle ? 1u : 0u;
    if(!arena->Commit(w.pcr,0x14000) || !arena->Commit(w.stack,size))return noMem;
    w.handle=CreateManualEvent(*arena,false);
    if(!w.handle)return noMem;
    if(!RegisterSyncThread(w.pcr,w.object,w.pcr+0x2000)){
        CloseEventHandle(w.handle);return noMem;
    }
    auto* p=ptr(w.pcr,0x2d8);auto* k=ptr(w.object,0xab0);
    write(p,w.pcr+0x4000);write(p+0x70,w.stack+size);write(p+0x74,w.stack);write(p+0x2a8,w.pcr+0x100);
    write(k,0x06000000);write(k+0x5c,w.stack+size);write(k+0x60,w.stack);write(k+0x64,w.stack+size-256);
    k[0x6c]=2;k[0x72]=k[0x73]=1;
    write(k+0xd0,w.stack);write(k+0x14c,w.id);write(k+0x150,routine);write(k+0x16c,flags);
    if(flags>>24)k[0xbf]=p[0x10c]=B(std::countr_zero(flags>>24));
    w.ctx.r1.u64=w.stack+size-256;w.ctx.r13.u64=w.pcr;
    w.ctx.r3.u64=startup?routine:w.arg;w.ctx.r4.u64=startup?w.arg:0;
    w.parallel=parallelAllowed && (internal || runsBeside(routine));
    if(!launch(w)){
        UnregisterSyncThread(w.pcr);CloseEventHandle(w.handle);
        throw std::runtime_error("Unable to start a native worker");
    }
    {
        std::lock_guard lock(registry);
        pool[count++]=std::move(holder);
    }
    if(internal)mixer=&w;
    if(handle)write(ptr(handle),flags&0x80?w.object:w.handle);
    if(id)write(ptr(id),w.id);
    startupLog.note(std::string(internal?"Mixer worker ":routine==graphicsEntry?"Graphics worker ":routine==binkEntry?"Movie worker ":"Title worker ")+
        std::to_string(w.id)+" at "+hex(routine)+(w.suspended?" suspended":routine==binkEntry?" queued":" started"));
    // The Bink parent publishes its ready bit just after CreateThread
    // returns. Entering this child inline would spin before that store.
    if(!w.suspended && (w.parallel || (!current && routine!=binkEntry)))resume(w);
    return 0;
}
} // namespace

bool BindWorkers(guestmem::Arena& a){
    if(arena || !a.Base())return false;
    arena=&a;
    if(!ptr(mainObject,0xab0) || !ptr(mainPCR,0x2d8)){arena=nullptr;return false;}
    write(ptr(mainObject+0x14c),1);
    write(ptr(mainPCR+0x70),0x71040000);write(ptr(mainPCR+0x74),0x71000000);
    write(ptr(mainObject+0x5c),0x71040000);write(ptr(mainObject+0x60),0x71000000);
    workerHooks.delay=[](U p,T ns){wait(p,Reason::Delay,nullptr,ns);};
    workerHooks.waitUnlock=[](U p,const U* owner){wait(p,Reason::Lock,owner,forever);};
    workerHooks.waitHandle=[](U p,const U* state,T ns){wait(p,Reason::Handle,state,ns);};
    workerHooks.close=closeHandle;workerHooks.priority=priority;workerHooks.affinity=affinity;
    SetKeEventPump([](U p,U,T ns){return wait(p,Reason::Kernel,nullptr,ns);});
    parallelCheck=[]{if(self && self->stop)throw Cancel{};};
    return true;
}
void UnbindWorkers() noexcept{
    loggedPair=false;
    mixerPoll=nullptr;
    mixer=nullptr;
    // Stop the parallel workers first, while everything they use exists.
    for(auto& holder:pool)if(holder && holder->parallel){
        holder->stop=true;
        resume(*holder);
    }
    for(auto& holder:pool)if(holder && holder->parallel)holder->parked.take();
    for(auto& holder:pool)if(holder){
        auto& w=*holder;
        if(!w.parallel && w.reason!=Reason::Finished){w.cancel=true;resume(w);}
#ifdef __SWITCH2__
        threadWaitForExit(&w.thread);threadClose(&w.thread);
#else
        w.thread.join();
#endif
        if(!w.closed)CloseEventHandle(w.handle);
        UnregisterSyncThread(w.pcr);
        arena->Decommit(w.pcr,0x14000);arena->Decommit(w.stack,w.size);
        holder.reset();
    }
    for(auto [h,owner]:duplicateThreads)CloseEventHandle(h);
    duplicateThreads.clear();
    SetKeEventPump(nullptr);
    parallelCheck=nullptr;
    vblank=nullptr;workerHooks={};arena=nullptr;mainRefs=count=0;loggedGpuPoll=loggedMixPoll=false;
}
PPCContext* WorkerContext() noexcept{auto* w=running();return w?&w->ctx:nullptr;}
void AllowParallelWorkers(bool allow){parallelAllowed=allow;}
void SetWorkerVblank(bool (*fn)()){vblank=fn;}
void StartMixer(PPCFunc* body){
    PPCContext c{};
    c.r4.u64=0x40000;
    if(!body || !arena || current || mixer || create(c,body))
        throw std::runtime_error("Unable to start the audio callback worker");
    mixerPoll=pollMixer;
}
void YieldMixer(U pcr){wait(pcr,Reason::Mixer,nullptr,1000000);}
void PumpWorkers(){service();}
// The TU5 decoder can consume a burst of packets in one wake-up. Its
// reader and list locks are both released here. Only grant the bounded
// mixer handoff. Do not re-enter the scheduler or wake another reader.
extern "C" void band3_decoder_checkpoint(){
    if(!self && current && current->start==decoderEntry)MixerCheckpoint();
}
extern "C" void band3_chunk_poll(U pcr){
    if(!arena || self || pumping)return;
    // Synchronous archive parsing before the inflater starts is unaffected.
    for(const auto& w:pool)if(w && w->start==0x827caf80 && !w->suspended){
        if(pcr==mainPCR)service();
        return;
    }
}
extern "C" void band3_mix_poll(U pcr,U slot){
    if(!arena || (slot&3) || !ptr(slot,4))throw std::runtime_error("Invalid effect parameter buffer");
    if(!loggedMixPoll){
        loggedMixPoll=true;
        startupLog.note("Waiting for the mixer to release its effect parameter buffer");
    }
    const T start=now();
    for(;;){
        auto* address=ptr(slot,4);
        if(!address)throw std::runtime_error("Effect parameter buffer released during wait");
        U owner;std::memcpy(&owner,address,4);
        if(owner!=UINT32_MAX)return;
        if(now()-start>=5'000'000'000ULL)throw std::runtime_error("Mixer parameter wait exceeded five seconds");
        wait(pcr,Reason::Delay,nullptr,100000);
    }
}
extern "C" void band3_gpu_poll(U pcr,U slot,U caller){
    auto read=[](U p){U word=0;if(auto* addr=ptr(p))std::memcpy(&word,addr,4);return std::byteswap(word);};
    U device=read(slot);
    if(!ptr(slot,16) || !device || !ptr(device,11012))throw std::runtime_error("Invalid D3D wait state");
    if(!loggedGpuPoll){
        loggedGpuPoll=true;
        startupLog.note("Yielded to graphics workers during D3D fence wait at "+hex(caller));
    }
    // The caller uses the per-CPU clock in milliseconds to monitor a
    // stalled command producer. Initialize the stamp before the first yield.
    if(!read(slot+12))write(ptr(slot+12),U(now()/1000000));
    wait(pcr,Reason::Delay,nullptr,100000);
    if(auto* t=ptr(pcr+0x100+88))write(t,U(now()/1000000));
}
REX_EXTERN(__imp__ExCreateThread){
    if(!arena || base!=arena->Base())throw std::runtime_error("Invalid worker session");
    ctx.r3.u64=create(ctx);
}
REX_EXTERN(__imp__ExTerminateThread){
    if(!running())throw std::runtime_error("Main thread requested termination");
    throw Exit{ctx.r3.u32};
}
U openThread(Worker* w,U outAddress){
    std::lock_guard lock(registry);
    auto* out=ptr(outAddress);
    if(!out)return invalid;
    // A null worker denotes the main thread, live until teardown.
    auto alias=CreateManualEvent(*arena,w && w->reason==Reason::Finished);
    if(!alias)return noMem;
    try{duplicateThreads.emplace(alias,w);}
    catch(...){CloseEventHandle(alias);return noMem;}
    write(out,alias);
    return 0;
}
REX_EXTERN(__imp__ObOpenObjectByPointer){
    U object=ctx.r3.u32;
    auto* w=byObject(object);
    if(!arena || arena->Base()!=base || (!w && object!=mainObject)){ctx.r3.u64=badHandle;return;}
    ctx.r3.u64=openThread(w,ctx.r4.u32);
}
REX_EXTERN(__imp__NtDuplicateObject){
    // XHVEngineCreate retains a second reference to its worker thread.
    const U h=ctx.r3.u32,options=ctx.r5.u32;
    auto* w=byHandle(h);
    if(!arena || arena->Base()!=base || (!w && h!=0xfffffffe && !duplicateThreads.contains(h))){
        ctx.r3.u64=badHandle;return;
    }
    if(options>1){ctx.r3.u64=invalid;return;}
    if(ctx.r4.u32){
        if(auto error=openThread(w,ctx.r4.u32)){ctx.r3.u64=error;return;}
    }else if(!options){ctx.r3.u64=invalid;return;}
    if(options && h!=0xfffffffe)closeHandle(h);
    ctx.r3.u64=0;
}
REX_EXTERN(__imp__NtResumeThread){
    auto* w=byHandle(ctx.r3.u32);
    if(!w){ctx.r3.u64=badHandle;return;}
    if(ctx.r4.u32){
        auto* prior=ptr(ctx.r4.u32);if(!prior){ctx.r3.u64=invalid;return;}
        write(prior,w->suspended);
    }
    if(w->suspended){w->suspended=false;if(w->parallel || !current)resume(*w);}
    ctx.r3.u64=0;
}
REX_EXTERN(__imp__ObReferenceObjectByHandle){
    std::lock_guard lock(registry);
    const auto h=ctx.r3.u32;
    auto* w=byHandle(h);
    if(!w && h!=0xfffffffe && !duplicateThreads.contains(h)){ctx.r3.u64=badHandle;return;}
    if(ctx.r4.u32 && ctx.r4.u32!=image::kThreadObjectType){ctx.r3.u64=0xc0000024;return;}
    auto* out=ptr(ctx.r5.u32);
    if(!out){ctx.r3.u64=invalid;return;}
    write(out,w?w->object:mainObject);
    ++(w?w->refs:mainRefs);
    ctx.r3.u64=0;
}
REX_EXTERN(__imp__ObLookupThreadByThreadId){
    std::lock_guard lock(registry);
    auto* out=ptr(ctx.r4.u32);
    if(!out){ctx.r3.u64=invalid;return;}
    auto id=ctx.r3.u32;
    if(!id||id>count+1){ctx.r3.u64=badHandle;return;}
    Worker* w=id==1?nullptr:pool[id-2].get();
    write(out,w?w->object:mainObject);
    ++(w?w->refs:mainRefs);
    ctx.r3.u64=0;
}
REX_EXTERN(__imp__ObDereferenceObject){
    std::lock_guard lock(registry);
    auto* w=byObject(ctx.r3.u32);
    U* refs=w?&w->refs:ctx.r3.u32==mainObject?&mainRefs:nullptr;
    if(!refs || !*refs)throw std::runtime_error("Invalid thread object release");
    --*refs;ctx.r3.u64=0;
}
} // namespace band3::nx2
