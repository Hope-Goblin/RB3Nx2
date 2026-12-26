// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <algorithm>
#include <chrono>

namespace band3::nx2 {
// Loading time per frame during a menu change. A slice that fits beside the
// frame's own work keeps all 60 pictures and still loads for longer per second
// than a large slice, which makes every frame miss one or two refreshes. After
// a while, or when the frames miss their refresh anyway, only speed matters.
struct LoadPace {
    using Clock=std::chrono::steady_clock;
    using Ms=std::chrono::duration<float,std::milli>;
    static constexpr float first=7.f,least=4.f,most=8.f;
    static constexpr float onTime=19.f,frame=14.f; // one 60 Hz refresh
    static constexpr auto patience=std::chrono::milliseconds(1500);
    static constexpr auto pause=std::chrono::milliseconds(250); // a new menu change
    Clock::time_point begin{},last{};
    float slice=first,before{};
    unsigned good{},late{};
    bool gaveUp{},running{};

    // Call once per loader poll of a menu change. False asks for the large slice.
    bool smooth(Clock::time_point now){
        const auto gap=now-last;
        last=now;
        if(!running || gap>pause){
            begin=now;slice=first;before=0;good=late=0;gaveUp=false;running=true;
            return true;
        }
        if(gaveUp || now-begin>=patience)return false;
        // World and overlay pictures alternate and cost different amounts.
        const float one=Ms(gap).count(),ms=before?(before+one)/2:one;
        before=one;
        if(ms>onTime){
            good=0;
            if(slice>least)slice=std::max(least,slice-1.f);
            else if(++late>=6)gaveUp=true;
        }else{
            late=0;
            if(ms>=frame && ++good>=8){good=0;slice=std::min(most,slice+.5f);}
        }
        return !gaveUp;
    }
};
} // namespace band3::nx2
