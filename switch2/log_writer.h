// SPDX-License-Identifier: GPL-2.0-only
// Owns the thread behind StartupLog::later(). Lives as long as the scene.
#pragma once
#include "startup_log.h"
#include <atomic>
#ifdef __SWITCH2__
#include <switch.h>
#else
#include <semaphore>
#include <thread>
#endif

namespace band3::nx2 {
class LogWriter {
#ifdef __SWITCH2__
    UEvent event{};
    ::Thread worker{};
    void wait(){while(R_FAILED(waitSingle(waiterForUEvent(&event),UINT64_MAX))){}}
    void post(){ueventSignal(&event);}
#else
    std::binary_semaphore event{0};
    std::thread worker;
    void wait(){event.acquire();}
    void post(){event.try_acquire();event.release();}
#endif
    std::atomic<bool> stopping{false};
    bool active=false;
    static inline LogWriter* current=nullptr;
    static void entry(void* self){
        auto& w=*static_cast<LogWriter*>(self);
        do{
            w.wait();
            try{startupLog.flush();}catch(...){}
        }while(!w.stopping.load(std::memory_order_acquire));
    }
public:
    LogWriter()=default;
    LogWriter(const LogWriter&)=delete;
    LogWriter& operator=(const LogWriter&)=delete;
    ~LogWriter(){stop();}
    bool start(){
        if(active || current)return active;
#ifdef __SWITCH2__
        ueventCreate(&event,true);
        // Beside the guitar reader. A write is a short request to the card service.
        auto rc=threadCreate(&worker,entry,this,nullptr,64*1024,0x2c,3);
        if(R_FAILED(rc))rc=threadCreate(&worker,entry,this,nullptr,64*1024,0x2c,-2);
        if(R_FAILED(rc))return false;
        if(R_FAILED(threadStart(&worker))){threadClose(&worker);return false;}
#else
        try{worker=std::thread(entry,this);}catch(...){return false;}
#endif
        active=true;
        current=this;
        startupLogWake.store([]{current->post();},std::memory_order_release);
        return true;
    }
    // Everything queued is on the card when this returns.
    void stop(){
        if(!active)return;
        startupLogWake.store(nullptr,std::memory_order_release);
        stopping.store(true,std::memory_order_release);
        post();
#ifdef __SWITCH2__
        threadWaitForExit(&worker);
        threadClose(&worker);
#else
        worker.join();
#endif
        active=false;
        stopping.store(false,std::memory_order_release);
        current=nullptr;
        try{startupLog.flush();}catch(...){}
    }
};
} // namespace band3::nx2
