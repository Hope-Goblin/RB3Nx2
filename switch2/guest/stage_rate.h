// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <algorithm>
#include <cstdint>
#include <utility>

namespace band3::nx2 {
// TU5 normally alternates a world (1) with a post (2). Charge the world
// against the gap since the preceding *fresh* highway frame. Cheap post
// ticks alone must never qualify the scene for more work.
class StageRate {
    uint64_t elapsed{},worldTime{},cooldown{};
    unsigned count{},worlds{},late{};
    uint32_t budget{};
    unsigned paced{},views{};
    uint32_t widest{},drainAtStart{},longest{},longestWorld{};
    uint64_t held{};      // time spent at a raised rate since it began
    uint64_t excused{};   // held time before another hitch is forgiven
    unsigned strikes{};   // raised rates lost soon after they began
    int32_t lastSong=-1;
    unsigned stalls{};    // ticks in a row without a newer song time
    bool full=false,second=false,alternating=false,nextPair=false;
    void clearWindow(){
        elapsed=worldTime=count=worlds=late=0;
        paced=views=widest=longest=longestWorld=0;
    }
    void backOff(){
        // A rate that keeps failing in the same scene is more visible than
        // either steady rate. Wait longer each time, up to four times. The
        // first loss is often just a song's opening, with its new cameras.
        if(held>=20'000'000)strikes=0;
        cooldown=6'000'000ull<<std::min(strikes,2u);
        ++strikes;held=excused=0;
        full=alternating=nextPair=false;
        clearWindow();
        ++fallbacks;
    }
public:
    uint64_t fallbacks{},partialTrials{},interruptions{};
    void suspend(){
        full=second=alternating=nextPair=false;
        lastSong=-1;held=excused=0;stalls=0;
        clearWindow();
    }
    // Always let the title advance its own counter, including locked,
    // forced and reset frames. A change of cadence starts on a real 1.
    bool promote(uint32_t cmd,int32_t song,bool eligible,bool force=false){
        if(!eligible || (cmd!=1 && cmd!=2) || song<=0){
            suspend();
            return false;
        }
        // After a long frame the next tick can follow within a few
        // milliseconds and still see the same song time, or one corrected
        // slightly back. Only a time that stands still is a pause.
        stalls=lastSong>=0 && song<=lastSong && lastSong-song<=20?stalls+1:0;
        const bool advancing=lastSong>=0 && song-lastSong<250 && (song>lastSong || (stalls && stalls<=2));
        if(!advancing){
            interruptions+=lastSong>=0;
            suspend();
        }
        lastSong=song;
        if(cmd==2)return std::exchange(second,false);
        second=advancing && (full || force || (alternating && nextPair));
        if(alternating)nextPair=!nextPair;
        return second;
    }
    void sample(uint32_t gap,bool world,bool promoted,unsigned displayed=0,
                uint32_t peak=0,uint32_t drains=0){
        if(lastSong<0 || !gap || (!alternating && promoted!=full))return;
        if(gap>=250'000){suspend();return;}
        if(cooldown){
            cooldown-=std::min<uint64_t>(cooldown,gap);
            return;
        }
        if(!count && !alternating)drainAtStart=drains;
        if(displayed && peak){++paced;views+=displayed;widest=std::max(widest,peak);}
        elapsed+=gap;
        ++count;
        longest=std::max(longest,gap);
        if(world){worldTime+=gap;++worlds;longestWorld=std::max(longestWorld,gap);}
        if(full || alternating)held+=gap;
        if(gap>34'000)++late;
        if(alternating){
            // Add a real TU5 venue on every second post, preserving each
            // original world/post pair. Give up immediately on a lost
            // highway lock, an audio underrun or a visible hitch. Never
            // let extra submissions hide a drop in actual game updates.
            if(paced!=count || drains!=drainAtStart || widest>45'000 || gap>65'000 ||
               (count>=24 && (elapsed>uint64_t(budget)*count || elapsed>20'000ull*views)))
                backOff();
            else if(count>=24)clearWindow();
        }else if(full){
            // Fall back promptly on sustained stalls, or a measurable
            // highway regression against this scene's paired baseline.
            // One long frame is a disc read or a new shader, which the lower
            // rate would show as well. Forgive one every five seconds.
            if(late>=3)backOff();
            else if(count>=16){
                const bool excuse=late==1 && held>=excused;
                const uint64_t skip=excuse?longest:0;
                if(elapsed-skip>uint64_t(budget)*(count-excuse))backOff();
                else{
                    if(excuse && elapsed>uint64_t(budget)*count)excused=held+5'000'000;
                    clearWindow();
                }
            }
        }else if(count>=48){
            // One disc read or shader warm-up must not hide a scene that
            // fits. Leave the longest late gap out of the averages.
            const uint64_t skip=late==1?longest:0,skipWorld=skip==longestWorld?skip:0;
            const uint64_t ticks=count-(skip!=0),venues=worlds-(skipWorld!=0);
            const uint64_t total=elapsed-skip;
            if(worlds>=22 && worlds<=26 && late<=1 && total<=24'000*ticks &&
               worldTime-skipWorld<=26'000*venues){
                budget=std::clamp<uint32_t>(uint32_t(total*108/(100*ticks)),17'000,26'000);
                full=true;
            }else if(paced==count && drains==drainAtStart && worlds>=22 && worlds<=26 &&
                     elapsed<=26'000ull*count && worldTime<=32'000ull*worlds &&
                     elapsed<=19'230ull*views && widest<=35'000 && views>count){
                // In-between highway images can cover a slightly heavier
                // venue. Trial three real venue updates per four ticks.
                budget=std::min<uint32_t>(uint32_t(elapsed*108/(100*count)),28'000);
                alternating=nextPair=true;
                ++partialTrials;
            }
            clearWindow();
        }
    }
};
} // namespace band3::nx2
