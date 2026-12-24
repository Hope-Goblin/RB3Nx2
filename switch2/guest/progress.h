// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <atomic>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <string_view>
namespace band3::nx2 {
// Snapshot both values together. Screen entry can run on a different
// guest worker. Recording the counters here never takes the mixer lock or
// writes to storage from the audio callback.
inline std::atomic<uint64_t> audioProgress{};
// Known panel loads can block the next callback long enough to drain a
// normal queue. Ask the owner for a single refill before that work starts.
inline std::atomic<bool> requestMenuLead{};
inline void PrepareMenuAudio(){requestMenuLead.store(true,std::memory_order_relaxed);}
inline void RecordAudioProgress(uint32_t blocks,uint32_t drains){
    audioProgress.store((uint64_t{blocks}<<32)|drains,std::memory_order_relaxed);
}
// These timestamps belong to one guest session. Keep the ordinary
// "Entering ..." records intact so earlier log readers still work.
struct Progress {
    using Clock=std::chrono::steady_clock;
    using Time=Clock::time_point;
    Time start{},movie{};
    std::string (*extra)()=nullptr;
    struct Phase {Time done{};const char* name{};};
    std::array<Phase,14> init{};
    void initialized(unsigned id,const char* name,Time now=Clock::now()) noexcept {
        if(started && !reported && id<init.size() && (!init[id].name || id==10))init[id]={now,name};
    }
    bool started=false,seenMovie=false,reported=false;
    unsigned warningWaits=0;
    unsigned nextWarningInterval(){
        // Keep the Fast cadence through the fade. Once the warning
        // is readable only the progress spinner is changing.
        if(!started || !seenMovie || reported)return 80;
        if(warningWaits<32){++warningWaits;return 80;}
        return 240;
    }
    static std::string elapsed(Time before,Time now){
        return std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(now-before).count());
    }
    void begin(Time now=Clock::now()){
        start=now;
        init={};
        warningWaits=0;
        RecordAudioProgress(0,0);
        requestMenuLead.store(false,std::memory_order_relaxed);
        started=true;
        seenMovie=reported=false;
    }
    void firstMovie(Time now=Clock::now()){
        if(started && !seenMovie){movie=now;seenMovie=true;}
    }
    std::string mark(std::string_view name,Time now=Clock::now()){
        if(!started)return {};
        auto line="\nElapsed "+elapsed(start,now)+" ms at "+std::string(name);
        if(seenMovie && !reported && name=="intro_movie_screen"){
            line+="\nFirst decoded movie to intro "+elapsed(movie,now)+" ms";
            std::sort(init.begin(),init.end(),[](auto& a,auto& b){return a.done<b.done;});
            for(auto& phase:init)if(phase.name)
                line+="\nBoot completed "+std::string(phase.name)+" at "+elapsed(start,phase.done)+" ms";
            reported=true;
        }
        const auto sound=audioProgress.load(std::memory_order_relaxed);
        if(sound>>32)
            line+="\nAudio at "+std::string(name)+" "+std::to_string(sound>>32)+" blocks, "+
                std::to_string(uint32_t(sound))+" drains";
        if(extra && (sound>>32))line+="\n"+extra();
        return line;
    }
};
inline Progress progress;
}
