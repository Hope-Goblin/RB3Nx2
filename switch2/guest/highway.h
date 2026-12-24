// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "highway_clock.h"
#include "raster_worker.h"
#include "../gpu/track_motion.h"
#include "../gpu/vulkan.h"
#include "../startup_log.h"
#include "src/Render/scene_capture.h"
#include <array>
#include <cstdio>
#include <string>
#if defined(_WIN32) && !defined(__SWITCH2__)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace band3::nx2 {
// The display worker owns only the completed GPU batch, never the guest
// capture or the song clock. There is no frame queue. A fresh swap
// interrupts its timer and joins any submission before reusing the device.
class Highway {
    using Clock=std::chrono::steady_clock;
    static int64_t now(){
        return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
    }
    struct Redraw {
        gpu::Renderer* renderer{};
        int64_t slot{},correction{};
        std::array<int64_t,3> stamps{};
        std::array<unsigned,3> steps{};
        unsigned missed{},slow{},busy{};
        unsigned count{};
        std::atomic<bool> stop{};
#ifdef __SWITCH2__
        UEvent wake;
        Redraw(){ueventCreate(&wake,true);}
        void reset(){ueventClear(&wake);stop=false;}
        void cancel(){stop=true;ueventSignal(&wake);}
        void wait(int64_t us){waitSingle(waiterForUEvent(&wake),uint64_t(us)*1000);}
#elif defined(_WIN32)
        // A 16.7 ms semaphore timeout can round up to two Windows timer
        // ticks. Use a private interruptible timer, no global resolution change.
        HANDLE wake=CreateEventW(nullptr,TRUE,FALSE,nullptr);
        HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,2,TIMER_MODIFY_STATE|SYNCHRONIZE);
        ~Redraw(){if(timer)CloseHandle(timer);if(wake)CloseHandle(wake);}
        void reset(){if(wake)ResetEvent(wake);stop=false;}
        void cancel(){stop=true;if(wake)SetEvent(wake);}
        void wait(int64_t us){
            LARGE_INTEGER due{};due.QuadPart=-10*us;
            if(timer && wake && SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE)){
                HANDLE handles[]={wake,timer};
                if(WaitForMultipleObjects(2,handles,FALSE,100)!=WAIT_FAILED)return;
            }
            if(wake)WaitForSingleObject(wake,DWORD((us+999)/1000));
            else std::this_thread::sleep_for(std::chrono::microseconds(us));
        }
#else
        std::counting_semaphore<> wake{0};
        void reset(){while(wake.try_acquire()){}stop=false;}
        void cancel(){stop=true;wake.release();}
        void wait(int64_t us){wake.try_acquire_for(std::chrono::microseconds(us));}
#endif
        void operator()(){
            constexpr auto period=HighwayClock::period;
            for(unsigned n=1;n<=stamps.size();++n){
                const auto offset=correction+n*period;
                if(offset>60'000)return;
                const auto deadline=slot+n*period;
                while(!stop.load()){
                    auto us=deadline-now();
                    if(us<=0)break;
                    wait(us);
                }
                // Missed slots are dropped. Never burst stale notes onto
                // the display after a stall or a suspend.
                if(stop.load())return;
                if(now()-deadline>5'000){++missed;continue;}
                if(!renderer->redrawTrack(float(offset)*1e-6f)){++busy;return;}
                steps[count]=n;
                stamps[count++]=now();
                if(stamps[count-1]-deadline>8'000){++slow;return;}
            }
        }
    } job;
    RasterWorker worker;
    HighwayClock clock;
    uint64_t swap{},fresh{},additional{},backoffs{};
    int64_t last{},joinMax{};
    std::array<uint32_t,244> gaps{};
    unsigned used{},extras{},cooldown{},collisions{},healthy{};
    uint64_t missedSlots{},overruns{},busySlots{};
    bool planned{},submitted{},announced{};
    unsigned completedExtra{};
    uint32_t intervalPeak{};
    void sample(int64_t at,unsigned step){
        if(last && at>last){
            const auto gap=uint32_t(std::min<int64_t>(at-last,UINT32_MAX));
            if(used<gaps.size())gaps[used++]=gap;
            intervalPeak=std::max(intervalPeak,gap);
        }
        last=at;
#ifdef BAND3_NX2_FULL_HOST
        if(trace)std::printf("TrackOutput %llu %lld %lld %u\n",(unsigned long long)swap,
            (long long)at,(long long)(clock.visual+step*HighwayClock::period),step);
#endif
    }
public:
    bool enabled{},trace{};
    // Count completed submissions only, including the current live view.
    // The worker may already be scheduled for the next interval.
    unsigned intervalViews() const {
        return submitted && !cooldown && intervalPeak ? 1+completedExtra : 0;
    }
    uint32_t longestInterval() const {return intervalPeak;}
    void finish() noexcept {
        extras=completedExtra=intervalPeak=0;
        planned=submitted=false;
        if(!worker.occupied())return;
        const auto start=now();
        job.cancel();
        try{
            worker.join();
            const auto blocked=now()-start;
            joinMax=std::max(joinMax,blocked);
            if(blocked>4'000){
                // A single late VI acquisition should not disable redraws
                // for several seconds. Escalate on repeated collisions.
                cooldown=blocked>16'000?90u:std::min(90u,6u<<collisions);
                collisions=std::min(4u,collisions+1);healthy=0;++backoffs;
            }else if(++healthy>=60){healthy=collisions=0;}
            extras=job.count?job.steps[job.count-1]:0;
            completedExtra=job.count;
            additional+=job.count;
            missedSlots+=job.missed;overruns+=job.slow;busySlots+=job.busy;
            for(unsigned i=0;i<job.count;++i)sample(job.stamps[i],job.steps[i]);
        }catch(...){
            enabled=false;
            job.renderer->close();
            try{startupLog.note("Highway redraw failed, switching to software");}catch(...){}
        }
    }
    bool prepare(gpu::TrackMotion& motion,const render::FrameCapture& frame,int32_t current){
        if(!enabled || motion.invalid || !motion.count || motion.songMs<0 || current<0){reset();return false;}
        const auto& r=motion.ranges[0];
        if(r.begin<frame.post_boundary || r.end>frame.draws.size() || r.begin>=r.end){reset();return false;}
        const auto& draw=frame.draws[r.begin];
        if(draw.cam!=r.camera || draw.rect_shader>=0){reset();return false;}
        const auto& vp=draw.view_proj.m;
        const auto stamp=now();
        if(!clock.update({stamp,int64_t(motion.songMs)*1000,int64_t(current)*1000,
             r.camera,r.speed,vp[3][1],vp[3][3],vp[1][1],vp[1][3]},extras)){
            last=0;
            return false;
        }
        motion.sourceSeconds=float(clock.source)*1e-6f;
        motion.correctionSeconds=float(clock.correction)*1e-6f;
        planned=true;
        return true;
    }
    void presented(gpu::Renderer& renderer,uint64_t id,bool eligible){
        if(!planned || !eligible || !renderer.canRedrawTrack()){
            if(!eligible || planned)reset();
            return;
        }
        swap=id;
        ++fresh;
        const auto at=now();
        sample(at,0);
        clock.submitted(at);
        submitted=true;
    }
    void reset(){clock={};last=0;planned=submitted=false;}
    void schedule(gpu::Renderer& renderer){
        if(!submitted)return;
        if(cooldown){--cooldown;return;}
        if(!announced){
            announced=true;
            if(worker.start())startupLog.note(std::string("Highway redraw worker active")+worker.placement());
            else startupLog.note("Highway camera timing active, redraw worker unavailable");
        }
        if(!worker.available() || now()>=last+HighwayClock::period+5'000)return;
        job.renderer=&renderer;
        // Readback, shader upload or FIFO acquisition can consume most
        // of the first interval. Start after the fresh image was submitted.
        job.slot=std::max(clock.slot,last);
        job.correction=clock.correction;
        job.count=job.missed=job.slow=job.busy=0;
        job.reset();
        worker.schedule(job);
    }
    std::string stats(){
        if(!fresh)return {};
        std::sort(gaps.begin(),gaps.begin()+used);
        auto result=", highway fresh "+std::to_string(fresh)+", redraws "+std::to_string(additional)+
            ", highway submit p95 "+std::to_string(used?gaps[(95*used-1)/100]:0)+
            " us, longest "+std::to_string(used?gaps[used-1]:0)+
            " us, redraw wait max "+std::to_string(joinMax)+" us, redraw backoffs "+std::to_string(backoffs)+
            ", late redraws "+std::to_string(missedSlots)+", slow redraws "+std::to_string(overruns)+
            ", busy redraws "+std::to_string(busySlots);
        used=0;joinMax=0;
        return result;
    }
};
} // namespace band3::nx2
