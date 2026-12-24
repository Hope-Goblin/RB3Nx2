// SPDX-License-Identifier: GPL-2.0-only
// Synthetic guest entry points exercise the real cooperative scheduler.
// Link workers, threads, sync, ke_events, events, notify, files, content, rexfs/mount,
// guestmem/arena and guestmem/exports. No title data or dispatch table needed.
#include "../guest/workers.h"
#include "../guest/worker_hooks.h"
#include "../guest/threads.h"
#include "../guest/sync.h"
#include "../guest/ke_events.h"
#include "../guest/events.h"
#include "../guest/files.h"
#include "../guest/notify.h"
#include "../guestmem/exports.h"
#include "../image/metadata.h"
#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace band3::nx2 {
extern "C" void band3_mix_poll(uint32_t,uint32_t);
REX_EXTERN(__imp__ExCreateThread);
REX_EXTERN(__imp__ExTerminateThread);
REX_EXTERN(__imp__NtResumeThread);
REX_EXTERN(__imp__NtDuplicateObject);
REX_EXTERN(__imp__ObOpenObjectByPointer);
REX_EXTERN(__imp__ObReferenceObjectByHandle);
REX_EXTERN(__imp__ObDereferenceObject);
REX_EXTERN(__imp__ObLookupThreadByThreadId);
REX_EXTERN(__imp__KeSetBasePriorityThread);
REX_EXTERN(__imp__KeQueryBasePriorityThread);
REX_EXTERN(__imp__KeSetAffinityThread);
REX_EXTERN(__imp__KeDelayExecutionThread);
REX_EXTERN(__imp__KeSetEvent);
REX_EXTERN(__imp__KeWaitForSingleObject);
REX_EXTERN(__imp__KeWaitForMultipleObjects);
REX_EXTERN(__imp__KeTlsAlloc);
REX_EXTERN(__imp__KeTlsGetValue);
REX_EXTERN(__imp__KeTlsSetValue);
REX_EXTERN(__imp__KeTlsFree);
REX_EXTERN(__imp__NtWaitForSingleObjectEx);
REX_EXTERN(__imp__NtWaitForMultipleObjectsEx);
REX_EXTERN(__imp__NtCreateSemaphore);
REX_EXTERN(__imp__NtReleaseSemaphore);
REX_EXTERN(__imp__NtClose);
REX_EXTERN(__imp__RtlInitializeCriticalSection);
REX_EXTERN(__imp__RtlEnterCriticalSection);
REX_EXTERN(__imp__RtlLeaveCriticalSection);

namespace {
using U=uint32_t;
constexpr U proc=0x70000000,mainPCR=proc+0x1000,mainObject=proc+0x2000,mainTLS=proc+0x3000;
constexpr U scratch=0x71000100,handleOut=scratch,idOut=scratch+4,objectOut=scratch+8,
            prev=scratch+12,ready=scratch+16,request=scratch+32,lock=scratch+48,
            interval=scratch+80,poll=scratch+88,privateOut=scratch+96,group=scratch+104;
constexpr U bodyAddress=0x82280000,startAddress=0x82280100;
constexpr U invalid=0xc000000d,badHandle=0xc0000008,timeout=0x102;
enum Job:U {Normal,Delay,Terminate,Lock,HandleWait,Group,Throw,Render,Produce,Park,Unused,
            FirstReader,SecondReader,Writer,Count};
struct Task {U handle{},id{},object{},pcr{},entered{},left{},completed{};};
std::array<Task,Count> tasks;
guestmem::Arena memory;
const auto owner=std::this_thread::get_id();
U slot,gateHandle;
U mixRuns;
bool gateMixer;
bool pairNext;
U sequence;
constexpr U startWrite=scratch+304,startRead=scratch+320;
constexpr U producerPC=0x82bf3b60,connection=scratch+128,blockRequest=scratch+192,
            blockReady=scratch+208,quit=scratch+224,other=scratch+240,
            inputs=scratch+256,outputs=scratch+272;
void put(U at,U value){
    value=std::byteswap(value);
    std::memcpy(memory.Translate(at,4),&value,4);
}
void waitAudio(PPCContext& ctx,bool producer){
    ctx.lr=producer?0x82bf3b2c:0x82bf70e8;
    ctx.r31.u32=connection;
    ctx.r3.u32=producer?3:2;
    ctx.r4.u32=producer?inputs:outputs;
    ctx.r5.u32=ctx.r7.u32=1;
    ctx.r8.u32=ctx.r9.u32=0;
    __imp__KeWaitForMultipleObjects(ctx,memory.Base());
    assert(ctx.r3.u32==(producer?2u:1u));
}
U read(U address){
    U value;
    auto* p=memory.Translate(address,4);
    assert(p);
    std::memcpy(&value,p,4);
    return std::byteswap(value);
}
U invoke(PPCFunc* fn,U a=0,U b=0,U c=0,U d=0,U e=0,U f=0,U g=0){
    PPCContext regs{};
    regs.r13.u64=WorkerContext()?WorkerContext()->r13.u32:mainPCR;
    regs.r3.u64=a;regs.r4.u64=b;regs.r5.u64=c;
    regs.r6.u64=d;regs.r7.u64=e;regs.r8.u64=f;regs.r9.u64=g;
    fn(regs,memory.Base());
    return regs.r3.u32;
}
void runMixer(PPCContext& ctx,uint8_t* base){
    assert(base==memory.Base() && WorkerContext()==&ctx);
    for(;;){
        ++mixRuns;
        MixerCheckpoint(); // no recursive handoff
        if(pairNext){
            pairNext=false;
            assert(!SignalKeEvent(blockRequest));
            waitAudio(ctx,false);
            ++mixRuns;
        }
        if(gateMixer){
            gateMixer=false;
            assert(invoke(__imp__NtWaitForSingleObjectEx,gateHandle,1)==0);
            ++mixRuns;
        }
        YieldMixer(ctx.r13.u32);
        assert(WorkerContext()==&ctx);
    }
}
void runJob(PPCContext& ctx,uint8_t* base){
    const U job=ctx.r3.u32;
    assert(job<Count && base==memory.Base() && WorkerContext()==&ctx);
    assert(std::this_thread::get_id()!=owner);
    auto& task=tasks[job];
    ++task.entered;
    struct Cleanup{Task& task;~Cleanup(){++task.left;}} cleanup{task};
    const auto pcr=task.pcr=ctx.r13.u32;
    assert(pcr!=mainPCR && memory.Translate(read(pcr),4));
    const auto object=read(pcr+0x100);
    const auto top=read(pcr+0x70),bottom=read(pcr+0x74);
    assert(top-bottom==0x10000 && ctx.r1.u32==top-256 && memory.Translate(bottom,top-bottom));
    assert(read(object+0x5c)==top && read(object+0x60)==bottom);
    assert(read(object+0x68)!=mainTLS && read(object+0x84)==proc);
    assert(invoke(__imp__ObReferenceObjectByHandle,0xfffffffe,image::kThreadObjectType,privateOut)==0);
    assert(read(privateOut)==object);
    invoke(__imp__ObDereferenceObject,object);
    assert(invoke(__imp__KeTlsGetValue,slot)==0);
    assert(invoke(__imp__KeTlsSetValue,slot,0xf000+job)==1);
    switch(job){
    case Normal:
        assert(invoke(__imp__KeWaitForSingleObject,request,3,1)==0);
        assert(WorkerContext()==&ctx && invoke(__imp__KeTlsGetValue,slot)==0xf000+job);
        assert(invoke(__imp__KeSetEvent,ready,1)==0);
        break;
    case Delay:
        assert(invoke(__imp__KeDelayExecutionThread,1,0,interval)==0);
        break;
    case Terminate:
        invoke(__imp__ExTerminateThread,0x12345678);
        assert(false);
        break;
    case Lock:
        invoke(__imp__RtlEnterCriticalSection,lock);
        assert(read(lock+0x18)==object);
        invoke(__imp__RtlLeaveCriticalSection,lock);
        break;
    case HandleWait:
        assert(invoke(__imp__NtWaitForSingleObjectEx,gateHandle,1)==0);
        break;
    case Group:
        assert(invoke(__imp__NtWaitForMultipleObjectsEx,2,group,0,1,0,0)==0);
        break;
    case Throw:
        assert(invoke(__imp__KeWaitForSingleObject,request,3,1)==0);
        throw std::runtime_error("synthetic worker failure");
    case Render:{
        const U before=mixRuns;
        gateMixer=true;
        std::this_thread::sleep_for(std::chrono::milliseconds(6));
        MixerCheckpoint();
        assert(mixRuns==before+1 && !gateMixer && WorkerContext()==&ctx);
        assert(invoke(__imp__KeTlsGetValue,slot)==0xf000+job);
        // The callback is now waiting on its own event. A second render
        // checkpoint must leave that wait entirely to the normal scheduler.
        std::this_thread::sleep_for(std::chrono::milliseconds(6));
        MixerCheckpoint();
        assert(mixRuns==before+1 && WorkerContext()==&ctx);
        break;
    }
    case Produce:
        waitAudio(ctx,true);
        assert(!SignalKeEvent(blockReady));
        break;
    case Park:
        invoke(__imp__KeWaitForSingleObject,request,3,1);
        assert(false); // cancellation unwinds the parked call
        break;
    case Writer:
        assert(invoke(__imp__KeWaitForSingleObject,startWrite,3,1)==0);
        assert(sequence==0);
        ++sequence;
        put(startRead+4,1); // direct header write between scheduler probes
        break;
    case FirstReader:
    case SecondReader:
        assert(invoke(__imp__KeWaitForSingleObject,startRead,3,1)==0);
        assert(sequence==(job==FirstReader?1u:2u));
        ++sequence;
        break;
    default:assert(false);
    }
    ++task.completed;
    ctx.r3.u64=0x40+job;
}
void runStartup(PPCContext& ctx,uint8_t* base){
    assert(ctx.r3.u32==bodyAddress && ctx.r4.u32==Normal);
    auto* fn=rex::runtime::ResolveIndirectFunction(ctx.r3.u32);
    ctx.r3.u64=ctx.r4.u32;
    fn(ctx,base);
}
Task& start(Job job,U flags=0){
    auto& task=tasks[job];
    assert(invoke(__imp__ExCreateThread,handleOut,0x10000,idOut,
                  job==Normal?startAddress:0,job==Produce?producerPC:bodyAddress,job,flags)==0);
    assert(!WorkerContext());
    task.id=read(idOut);task.handle=read(handleOut);
    assert(task.id>1 && task.handle);
    assert(invoke(__imp__ObReferenceObjectByHandle,task.handle,image::kThreadObjectType,objectOut)==0);
    task.object=read(objectOut);
    assert(read(task.object+0x14c)==task.id);
    assert(invoke(__imp__ObLookupThreadByThreadId,task.id,objectOut)==0 && read(objectOut)==task.object);
    invoke(__imp__ObDereferenceObject,task.object);
    invoke(__imp__ObDereferenceObject,task.object);
    return task;
}
void close(Task& t){
    assert(invoke(__imp__NtClose,t.handle)==0);
    assert(invoke(__imp__NtClose,t.handle)==badHandle);
    assert(invoke(__imp__NtWaitForSingleObjectEx,t.handle,1,0,poll)==badHandle);
    assert(invoke(__imp__NtResumeThread,t.handle,prev)==badHandle);
}
void session(){
    using namespace std::chrono;
    tasks={};
    assert(memory.Reserve() && memory.Commit(proc,0x4000) && memory.Commit(0x71000000,0x40000));
    assert(guestmem::Bind(memory) && BindSync(memory,proc,64) && BindEvents(memory));
    assert(BindFiles(memory,std::filesystem::current_path()) && BindNotify(memory));
    assert(RegisterSyncThread(mainPCR,mainObject,mainTLS) && BindThreads(memory));
    assert(BindKeEvents(memory) && BindWorkers(memory) && !BindWorkers(memory));
    // A pending effect buffer needs an actual handoff to its producer.
    // The wait must not write its own value or livelock on the main CPU.
    std::memset(memory.Translate(ready,4),0xff,4);
    SetWorkerVblank([](){
        if(read(ready)!=UINT32_MAX)return false;
        std::memset(memory.Translate(ready,4),0x21,4);
        return true;
    });
    band3_mix_poll(mainPCR,ready);
    SetWorkerVblank(nullptr);
    assert(read(ready)==0x21212121);
    band3_mix_poll(mainPCR,ready);
    std::memset(memory.Translate(ready,4),0,4);
    bool invalidMix=false;
    try{band3_mix_poll(mainPCR,ready+1);}catch(const std::runtime_error&){invalidMix=true;}
    assert(invalidMix);
    const auto baseline=memory.CommittedBytes();
    *memory.Translate(request,1)=1; // auto-reset
    const auto duration=std::byteswap(uint64_t(0)-20000); // 2 ms in guest ticks
    std::memcpy(memory.Translate(interval,8),&duration,8);
    slot=invoke(__imp__KeTlsAlloc);
    assert(slot<64 && invoke(__imp__KeTlsSetValue,slot,0x1234)==1);
    assert(invoke(__imp__ExCreateThread,handleOut,0,handleOut,0,bodyAddress,Normal)==invalid);
    auto& first=start(Normal,1);
    PumpWorkers();
    assert(!first.entered && invoke(__imp__NtResumeThread,first.handle,prev)==0 && read(prev)==1);
    assert(first.entered==1 && !first.left && !first.completed);
    assert(invoke(__imp__NtResumeThread,first.handle,prev)==0 && read(prev)==0);
    assert(invoke(__imp__KeTlsGetValue,slot)==0x1234);
    assert(invoke(__imp__NtWaitForSingleObjectEx,first.handle,1,0,poll)==timeout);
    assert(invoke(__imp__KeSetBasePriorityThread,first.object,17)==0);
    assert(invoke(__imp__KeQueryBasePriorityThread,first.object)==17);
    assert(invoke(__imp__KeSetAffinityThread,first.object,4,prev)==0 && read(prev)==1);
    assert(*memory.Translate(first.pcr+0x10c,1)==2);
    assert(invoke(__imp__KeSetEvent,request,1)==0);
    assert(invoke(__imp__KeWaitForSingleObject,ready,3,1,0,0)==0);
    assert(first.completed==1 && first.left==1 && read(first.object+0x140)==0x40);
    assert(invoke(__imp__NtWaitForSingleObjectEx,first.handle,1,0,poll)==0);
    close(first);

    // Wake both readers in the same scan, after a later-created worker
    // of higher priority writes their manual event without KeSetEvent.
    sequence=0;
    auto& reader1=start(FirstReader);
    auto& reader2=start(SecondReader);
    auto& writer=start(Writer);
    assert(invoke(__imp__KeSetBasePriorityThread,writer.object,12)==0);
    put(startWrite+4,1);
    PumpWorkers();
    assert(sequence==3 && reader1.completed && reader2.completed && writer.completed);
    close(reader1);close(reader2);close(writer);

    const auto begin=steady_clock::now();
    auto& delayed=start(Delay);
    assert(!delayed.completed && !delayed.left);
    assert(invoke(__imp__NtWaitForSingleObjectEx,delayed.handle,1)==0);
    assert(steady_clock::now()-begin>=milliseconds(2) && delayed.completed==1);
    close(delayed);
    auto& exit=start(Terminate);
    assert(exit.left==1 && !exit.completed && read(exit.object+0x140)==0x12345678);
    close(exit);
    invoke(__imp__RtlInitializeCriticalSection,lock);
    invoke(__imp__RtlEnterCriticalSection,lock);
    auto& locked=start(Lock);
    assert(locked.entered==1 && !locked.completed && read(lock+0x18)==mainObject);
    invoke(__imp__RtlLeaveCriticalSection,lock);
    assert(invoke(__imp__NtWaitForSingleObjectEx,locked.handle,1)==0 && locked.completed==1);
    close(locked);
    gateHandle=CreateManualEvent(memory,false);
    auto& waiting=start(HandleWait);
    assert(!waiting.completed);
    assert(!invoke(__imp__NtDuplicateObject,waiting.handle,handleOut,0));
    U duplicate=read(handleOut);
    assert(duplicate && duplicate!=waiting.handle);
    close(waiting); // the parked worker survives closing its handle
    assert(invoke(__imp__NtWaitForSingleObjectEx,duplicate,1,0,poll)==timeout);
    assert(SetReadEvent(memory,gateHandle,true));
    PumpWorkers();
    assert(waiting.completed==1 && waiting.left==1);
    assert(!invoke(__imp__NtWaitForSingleObjectEx,duplicate,1,0,poll));
    assert(!invoke(__imp__ObOpenObjectByPointer,waiting.object,handleOut));
    U reopened=read(handleOut);
    assert(reopened!=duplicate && !invoke(__imp__NtWaitForSingleObjectEx,reopened,1,0,poll));
    assert(!invoke(__imp__NtClose,reopened));
    assert(!invoke(__imp__NtClose,duplicate));
    assert(invoke(__imp__NtClose,duplicate)==badHandle);
    assert(SetReadEvent(memory,gateHandle,false));
    assert(invoke(__imp__NtCreateSemaphore,group,0,0,2)==0);
    const auto semaphore=read(group);
    const auto packed=std::byteswap(gateHandle);
    std::memcpy(memory.Translate(group+4,4),&packed,4);
    auto& grouped=start(Group);
    assert(invoke(__imp__NtReleaseSemaphore,semaphore,1,0)==0);
    PumpWorkers();
    assert(grouped.entered==1 && !grouped.completed);
    assert(SetReadEvent(memory,gateHandle,true));
    assert(invoke(__imp__NtWaitForSingleObjectEx,grouped.handle,1)==0 && grouped.completed==1);
    assert(invoke(__imp__NtWaitForSingleObjectEx,semaphore,1,0,poll)==timeout);
    close(grouped);
    assert(invoke(__imp__NtClose,semaphore)==0);
    assert(invoke(__imp__NtClose,gateHandle)==0);

    auto& fault=start(Throw);
    SignalKeEvent(request);
    bool caught=false;
    try{PumpWorkers();}catch(const std::runtime_error& e){
        caught=std::string_view(e.what())=="synthetic worker failure";
    }
    assert(caught && !WorkerContext() && fault.left==1 && !fault.completed);
    assert(invoke(__imp__NtWaitForSingleObjectEx,fault.handle,1,0,poll)==0);
    close(fault);
    mixRuns=0;
    gateHandle=CreateManualEvent(memory,false);
    assert(!mixerPoll);
    StartMixer(runMixer);
    assert(mixerPoll && mixRuns==1);
    std::this_thread::sleep_for(milliseconds(6));
    MixerCheckpoint();
    assert(mixRuns==2 && !WorkerContext());
    auto& render=start(Render);
    assert(render.completed==1);
    close(render);
    const U blocked=mixRuns;
    assert(SetReadEvent(memory,gateHandle,true));
    PumpWorkers();
    assert(mixRuns==blocked+1 && !WorkerContext());
    assert(invoke(__imp__NtClose,gateHandle)==0);
    put(inputs,quit);put(inputs+4,other);put(inputs+8,blockRequest);
    put(outputs,quit);put(outputs+4,blockReady);
    *memory.Translate(blockRequest,1)=*memory.Translate(blockReady,1)=1;
    auto& producer=start(Produce);
    assert(producer.entered && !producer.completed);
    const auto beforePair=mixRuns;
    pairNext=true;
    // A mismatched connection must not dispatch the signaled producer.
    put(connection+40,blockReady);
    std::this_thread::sleep_for(milliseconds(6));
    MixerCheckpoint();
    assert(mixRuns==beforePair+1 && !producer.completed && !WorkerContext());
    put(connection+40,blockRequest);
    MixerCheckpoint();
    assert(mixRuns==beforePair+2 && producer.completed && !WorkerContext());
    close(producer);
    auto& parked=start(Park);
    auto& suspended=start(Unused,1);
    assert(parked.entered==1 && !parked.left && !suspended.entered);
    assert(invoke(__imp__KeTlsGetValue,slot)==0x1234);
    UnbindWorkers();
    assert(!WorkerContext() && !workerHooks.waitHandle && !workerHooks.delay && !mixerPoll);
    MixerCheckpoint();
    assert(parked.left==1 && !parked.completed && !suspended.entered);
    assert(!KeWaitReady(parked.pcr) && memory.CommittedBytes()==baseline);
    assert(invoke(__imp__NtClose,parked.handle)==badHandle);
    assert(invoke(__imp__KeTlsFree,slot)==1);
    UnbindKeEvents();
    assert(UnbindThreads());
    UnbindFiles();
    UnbindNotify();
    assert(UnbindEvents() && UnbindSync());
    guestmem::Unbind();
    memory.Reset();
}
// The audio workers run on their own threads. Real contention on every kind
// of object they share with the title must neither lose a wake-up nor a count.
constexpr U decoderPC=0x82bb4088,toDecoder=scratch+0x200,toProducer=scratch+0x210,done=scratch+0x220,
            tally=scratch+0x230,never=scratch+0x240,pings=scratch+0x250;
constexpr U rounds=4000;
enum Finish:U{Return,WaitEvent,WaitLock,WaitHandle,WaitGroup,Sleep,Fail};
U neverHandle,pingHandle;
bool parallelAudio=false;
std::atomic<U> parallelLeft;
void bump(){
    invoke(__imp__RtlEnterCriticalSection,lock);
    put(tally,read(tally)+1);
    invoke(__imp__RtlLeaveCriticalSection,lock);
}
void parallelJob(PPCContext& ctx,uint8_t* base){
    struct Left{~Left(){++parallelLeft;}} left;
    const U finish=ctx.r3.u32;
    const bool producer=read(read(ctx.r13.u32+0x100)+0x150)==producerPC;
    assert(parallelGuest && base==memory.Base() && WorkerContext()==&ctx);
    MixerCheckpoint(); // never enters the scheduler from here
    for(U i=0;i<rounds;++i){
        if(producer){
            // Auto-reset pair with the decoder.
            assert(invoke(__imp__KeSetEvent,toDecoder,1)==0);
            assert(invoke(__imp__KeWaitForSingleObject,toProducer,3,1)==0);
        }else{
            assert(invoke(__imp__KeWaitForSingleObject,toDecoder,3,1)==0);
            assert(invoke(__imp__KeSetEvent,toProducer,1)==0);
        }
        bump();
        if(!(i&63))assert(invoke(__imp__NtReleaseSemaphore,pingHandle,1,0)==0);
        if(!(i&1023))invoke(__imp__KeDelayExecutionThread,1,0,interval);
        assert(invoke(__imp__KeTlsSetValue,slot,i)==1 && invoke(__imp__KeTlsGetValue,slot)==i);
    }
    invoke(__imp__NtReleaseSemaphore,pingHandle,1,0);
    switch(finish){
    case WaitEvent:invoke(__imp__KeWaitForSingleObject,never,3,1);assert(false);break;
    case WaitLock:invoke(__imp__RtlEnterCriticalSection,lock+0x400);assert(false);break;
    case WaitHandle:invoke(__imp__NtWaitForSingleObjectEx,neverHandle,1);assert(false);break;
    case WaitGroup:invoke(__imp__NtWaitForMultipleObjectsEx,2,group,0,1,0,0);assert(false);break;
    case Sleep:for(;;)invoke(__imp__KeDelayExecutionThread,1,0,interval);
    case Fail:throw std::runtime_error("parallel failure");
    default:break;
    }
    ctx.r3.u64=0x77;
}
std::atomic<U> parallelMix;
void parallelMixer(PPCContext& ctx,uint8_t*){
    assert(parallelGuest);
    for(;;){++parallelMix;YieldMixer(ctx.r13.u32);}
}
void parallelSession(U producerEnd,U decoderEnd){
    using namespace std::chrono;
    assert(memory.Reserve() && memory.Commit(proc,0x4000) && memory.Commit(0x71000000,0x40000));
    assert(guestmem::Bind(memory) && BindSync(memory,proc,64) && BindEvents(memory));
    assert(BindFiles(memory,std::filesystem::current_path()) && BindNotify(memory));
    assert(RegisterSyncThread(mainPCR,mainObject,mainTLS) && BindThreads(memory));
    assert(BindKeEvents(memory));
    AllowParallelWorkers(true);
    assert(BindWorkers(memory));
    std::memset(memory.Translate(scratch,0x300),0,0x300);
    for(U e:{toDecoder,toProducer,done,never,pings})*memory.Translate(e,1)=1;
    const auto duration=std::byteswap(uint64_t(0)-5000);
    std::memcpy(memory.Translate(interval,8),&duration,8);
    invoke(__imp__RtlInitializeCriticalSection,lock);
    invoke(__imp__RtlInitializeCriticalSection,lock+0x400);
    invoke(__imp__RtlEnterCriticalSection,lock+0x400);
    slot=invoke(__imp__KeTlsAlloc);
    parallelLeft=0;parallelMix=0;
    neverHandle=CreateManualEvent(memory,false);
    assert(invoke(__imp__NtCreateSemaphore,group,0,0,0x7fff)==0);pingHandle=read(group);
    put(group,neverHandle);put(group+4,pingHandle);
    StartMixer(parallelMixer);
    assert(!WorkerContext());
    assert(invoke(__imp__ExCreateThread,handleOut,0x10000,idOut,0,producerPC,producerEnd,1)==0);
    const U producer=read(handleOut);
    assert(invoke(__imp__ExCreateThread,handleOut,0x10000,idOut,0,decoderPC,decoderEnd,1)==0);
    const U decoder=read(handleOut);
    std::this_thread::sleep_for(milliseconds(2));
    assert(read(tally)==0);
    assert(invoke(__imp__NtResumeThread,producer,prev)==0 && invoke(__imp__NtResumeThread,decoder,prev)==0);
    // The title contends for the same section while it waits on a semaphore.
    U mine=0;
    bool failed=false;
    try{
        const U all=2*(rounds/64+1)+2;
        for(U i=0;i<all;++i){
            assert(invoke(__imp__NtWaitForSingleObjectEx,pingHandle,1)==0);
            for(U j=0;j<50;++j){bump();++mine;}
            MixerCheckpoint();
        }
        assert(read(tally)==2*rounds+mine);
        if(producerEnd==Return)assert(invoke(__imp__NtWaitForSingleObjectEx,producer,1)==0);
        if(decoderEnd==Return)assert(invoke(__imp__NtWaitForSingleObjectEx,decoder,1)==0);
        for(U i=0;i<20;++i){PumpWorkers();std::this_thread::sleep_for(milliseconds(1));}
    }catch(const std::runtime_error& e){
        failed=std::string_view(e.what())=="parallel failure";
        if(!failed)throw;
    }
    assert(failed==(producerEnd==Fail || decoderEnd==Fail));
    assert(parallelMix>2);
    const auto begin=steady_clock::now();
    UnbindWorkers();
    assert(steady_clock::now()-begin<milliseconds(500));
    assert(parallelLeft==2 && !WorkerContext() && !parallelCheck);
    const auto runs=parallelMix.load();
    std::this_thread::sleep_for(milliseconds(5));
    assert(runs==parallelMix);
    AllowParallelWorkers(false);
    invoke(__imp__RtlLeaveCriticalSection,lock+0x400);
    assert(invoke(__imp__NtClose,neverHandle)==0 && invoke(__imp__NtClose,pingHandle)==0);
    assert(invoke(__imp__KeTlsFree,slot)==1);
    UnbindKeEvents();
    assert(UnbindThreads());
    UnbindFiles();
    UnbindNotify();
    assert(UnbindEvents() && UnbindSync());
    guestmem::Unbind();
    memory.Reset();
}
} // namespace
} // namespace band3::nx2

PPCFunc* rex::runtime::ResolveIndirectFunction(uint32_t address){
    using namespace band3::nx2;
    if(parallelAudio && (address==producerPC || address==decoderPC))return parallelJob;
    if(address==bodyAddress || address==producerPC)return runJob;
    if(address==startAddress)return runStartup;
    throw std::runtime_error("Unexpected worker entry");
}
int main(){
    using namespace band3::nx2;
    assert(!BindWorkers(memory));
    session();
    session();
    parallelAudio=true;
    for(U a=Return;a<=Fail;++a)parallelSession(a,Fail-a);
    for(U i=0;i<8;++i)parallelSession(i%Fail,(i+1)%Fail);
    parallelAudio=false;
    session();
    std::puts("PASS native worker start, resume, TLS, waits, mixed handle groups, locks, failure, cancellation, rebind and parallel audio workers");
}
