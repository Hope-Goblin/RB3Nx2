// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "worker_hooks.h"
#include <atomic>
#include <chrono>
#include <exception>
#include <stdexcept>
#include <type_traits>
#ifdef __SWITCH2__
#include <switch.h>
#else
#include <semaphore>
#include <thread>
#endif

namespace band3::nx2 {
// libounce threadCreate documents core IDs 0..3. Leave all other bits
// alone, even if a future OS exposes a larger process mask.
constexpr int RasterCore(uint64_t allowed,unsigned current){
    for(unsigned core=0;core<4;++core)
        if(core!=current && (allowed&(uint64_t{1}<<core)))return int(core);
    return -1;
}
// Single job, single producer, no queued frames. Only native drawing runs
// here. The calling thread retains the scheduler and all guest access. A
// blocking draw returns after completion even if the mixer throws. The
// optional asynchronous job uses a persistent owner which outlives this
// worker. There can be at most one job in flight, with no pending queue.
class RasterWorker {
    struct Signal {
#ifdef __SWITCH2__
        UEvent event;
        Signal(){ueventCreate(&event,true);}
        void post(){ueventSignal(&event);}
        void take(){while(R_FAILED(waitSingle(waiterForUEvent(&event),UINT64_MAX))){}}
        bool waitSlice(){return R_SUCCEEDED(waitSingle(waiterForUEvent(&event),2'000'000));}
#else
        std::binary_semaphore event{0};
        void post(){event.release();}
        void take(){event.acquire();}
        bool waitSlice(){return event.try_acquire_for(std::chrono::milliseconds(2));}
#endif
    };
    struct Job{
        void (*draw)(void*);
        void* context;
        std::exception_ptr error{};
    };
    Signal begin,done;
    std::atomic<Job*> slot{};
    Job background{};
    bool pending=false;
    bool active=false,attempted=false,submitting=false;
#ifdef __SWITCH2__
    ::Thread worker{};
    int assignedCore=-1;
#else
    std::thread worker;
#endif
    static void entry(void* context){
        nativeRasterThread=true;
        auto& self=*static_cast<RasterWorker*>(context);
        for(;;){
            self.begin.take();
            auto* job=self.slot.load(std::memory_order_acquire);
            if(!job)break;
            try{job->draw(job->context);}
            catch(...){job->error=std::current_exception();}
            self.slot.store(nullptr,std::memory_order_release);
            self.done.post();
        }
    }
public:
    RasterWorker()=default;
    RasterWorker(const RasterWorker&)=delete;
    RasterWorker& operator=(const RasterWorker&)=delete;
    ~RasterWorker(){
        if(!active)return;
        if(pending)done.take();
        begin.post(); // no outstanding job, null slot signals shutdown
#ifdef __SWITCH2__
        threadWaitForExit(&worker);
        threadClose(&worker);
#else
        worker.join();
#endif
    }
    // When starting a second worker, require a distinct available CPU.
    // An owner with only two CPUs can still split while the venue is idle.
    bool start(const RasterWorker* other=nullptr) noexcept {
        if(attempted)return active;
        attempted=true;
#ifdef __SWITCH2__
        int priority=0;
        if(R_FAILED(svcGetThreadPriority(&priority,threadGetCurHandle())))return false;
        // The guest and sampler run on the default core. A long same-core
        // draw at the same priority could starve the two-millisecond pump.
        u64 mask=0;
        if(R_FAILED(svcGetInfo(&mask,InfoType_CoreMask,CUR_PROCESS_HANDLE,0)))mask=0;
        if(other && other->assignedCore>=0)mask&=~(uint64_t{1}<<other->assignedCore);
        const int core=RasterCore(mask,svcGetCurrentProcessorNumber());
        if(core<0){
            if(other)return false;
            if(priority<0 || priority>=63 ||
               R_FAILED(svcGetInfo(&mask,InfoType_PriorityMask,CUR_PROCESS_HANDLE,0)) ||
               !(mask&(u64{1}<<(priority+1))))return false;
            ++priority;
        }
        if(R_FAILED(threadCreate(&worker,entry,this,nullptr,1024*1024,priority,core<0?-2:core)))return false;
        assignedCore=core;
        if(R_FAILED(threadStart(&worker))){threadClose(&worker);return false;}
#else
        try{worker=std::thread(entry,this);}catch(...){return false;}
#endif
        active=true;
        return true;
    }
    const char* placement() const {
#ifdef __SWITCH2__
        return assignedCore>=0?" on alternate CPU":" at lower priority";
#else
        return "";
#endif
    }
    bool available() const noexcept { return active; }
    bool canSplit() const noexcept {
#ifdef __SWITCH2__
        if(assignedCore<0 || assignedCore==int(svcGetCurrentProcessorNumber()))return false;
#endif
        return active && !pending && !submitting && !nativeRasterThread;
    }
    bool occupied() const noexcept { return pending; }
    bool ready() const noexcept {
        return pending && !slot.load(std::memory_order_acquire);
    }
    // Only a persistent lvalue may be scheduled. The caller leaves the
    // object and all of its inputs alone until collect() or shutdown.
    template<class F>
    bool schedule(F& fn){
        if(!active || submitting || pending || nativeRasterThread)return false;
        background={[](void* p){(*static_cast<F*>(p))();},&fn};
        pending=true;
        slot.store(&background,std::memory_order_release);
        begin.post();
        return true;
    }
    bool collect(){
        if(!ready())return false;
        return join();
    }
    bool join(){
        if(!pending)return false;
        done.take();
        while(slot.load(std::memory_order_acquire)){}
        pending=false;
        if(background.error)std::rethrow_exception(background.error);
        return true;
    }
    template<class F>
    void draw(F&& render){
        draw(render,[]{});
    }
    // Join on both exception paths before either closure goes out of
    // scope. Only the owner may enter the guest mixer while work is live.
    template<class F,class G>
    void draw(F&& render,G&& local){
        // A new track frame never waits behind a slower background.
        if(nativeRasterThread || !active || pending){render();local();return;}
        using Fn=std::remove_reference_t<F>;
        Job job{[](void* fn){(*static_cast<Fn*>(fn))();},&render};
        if(submitting)throw std::logic_error("Nested software frame submission");
        submitting=true;
        slot.store(&job,std::memory_order_release);
        begin.post();
        std::exception_ptr serviceError;
        try{
            local();
            while(!done.waitSlice())MixerCheckpoint();
        }catch(...){
            serviceError=std::current_exception();
            done.take();
        }
        // The event is a wake-up. Also pair the worker's release store on
        // platforms where the user-mode event is outside the C++ library.
        while(slot.load(std::memory_order_acquire)){}
        submitting=false;
        if(serviceError)std::rethrow_exception(serviceError);
        if(job.error)std::rethrow_exception(job.error);
    }
};
}
