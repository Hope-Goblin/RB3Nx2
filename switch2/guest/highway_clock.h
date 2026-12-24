// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace band3::nx2 {
// Times are in microseconds. This clock drives the scrolling view only.
// The guest clock, inputs, score, audio and animation ticks stay untouched.
struct HighwayClock {
    static constexpr int64_t period=16'667;
    struct Sample {
        int64_t wall{},captured{},current{};
        uint32_t camera{};
        float speed{},y{},w{},dy{},dw{};
    } previous{};
    unsigned stable{};
    int64_t filtered{},slot{},visual{},source{},correction{};
    // Score the two *unblended* clocks at completed fresh submissions.
    // An alternating world/post cost can move the CPU sample around even
    // when the output surface and the guest are advancing in lockstep.
    int64_t reference{},finished{},lastReference{},lastSong{},advantage{};
    int mix{};
    void submitted(int64_t wall){
        const auto elapsed=wall-finished;
        const auto song=previous.current-lastSong;
        if(finished && elapsed>0 && elapsed<=200'000 && song>0 && song<=200'000){
            const auto error=[elapsed](int64_t delta){
                return std::min<int64_t>(20'000,std::abs(delta-elapsed));
            };
            // A long outlier cannot select a different clock. Estimate the
            // difference over about 24 frames and fade over at least 16.
            const auto diff=error(reference-lastReference)-error(song);
            advantage+=(diff-advantage)/24;
            const int desired=int(std::clamp<int64_t>((advantage-1'250)/94,0,16));
            mix+=std::clamp(desired-mix,-1,1);
        }else{
            advantage=0;
            mix=0;
        }
        finished=wall;lastReference=reference;lastSong=previous.current;
    }
    bool update(Sample s,unsigned extras){
        const auto p=previous;
        previous=s;
        const auto elapsed=s.wall-p.wall;
        const auto advance=s.captured-p.captured;
        const auto age=s.current-s.captured;
        const auto delta=s.current-p.current;
        // Reject intro fly-ins and camera switches even when the guest
        // reuses the same camera pointer. Both Y and W must account for
        // exactly the motion predicted by the preceding capture.
        const double distance=s.speed*(double(advance)*1e-6);
        const double residual=std::hypot(s.y-p.y+distance*s.dy,s.w-p.w+distance*s.dw);
        const double scale=s.speed*std::hypot(s.dy,s.dw);
        if(!s.camera || s.camera!=p.camera || s.speed!=p.speed || s.captured<0 ||
           elapsed<=0 || elapsed>200'000 || advance<=0 || advance>200'000 ||
           age<0 || age>180'000 || delta<=0 || delta>200'000 ||
           std::abs(delta-elapsed)>85'000 || !(scale>0.01) ||
           !(residual<=scale*0.0025) ||
           !(std::abs(p.dy-s.dy)+std::abs(p.dw-s.dw)<0.0001f)){
            stable=0;
            return false;
        }
        if(!stable++){
            finished=advantage=0;mix=0;
            filtered=s.current;slot=s.wall;visual=s.current-period;
            return false;
        }
        // Track wall time between calibrated song updates. Bleed off
        // residual error rather than echoing every audio-block boundary.
        filtered=s.current+std::clamp<int64_t>((filtered+elapsed-s.current)*7/8,-20'000,20'000);
        // A just-submitted intermediate frame owns its FIFO slot. Do not
        // spend that slot twice or let the next draw scroll backwards.
        slot=std::clamp(slot+(extras+1)*period,s.wall,s.wall+period);
        reference=filtered+(slot-s.wall)-period;
        auto target=reference+((s.current-period)-reference)*mix/16;
        target=std::max(target,visual+extras*period);
        source=age-period;
        correction=target-(s.current-period);
        if(correction>40'000 || correction< -20'000){
            stable=0;
            return false;
        }
        visual=target;
        return true;
    }
};
} // namespace band3::nx2
