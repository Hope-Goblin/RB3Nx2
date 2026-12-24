// SPDX-License-Identifier: GPL-2.0-only
#include "../guest/stage_rate.h"
#include <cassert>
#include <cstdio>

using band3::nx2::StageRate;

int main(){
    StageRate rate;
    int song=0;
    auto tick=[&](unsigned cmd,unsigned gap,bool promoted){
        song+=20;
        assert(rate.promote(cmd,song,true)==promoted);
        rate.sample(gap,promoted || cmd==1,promoted);
    };
    auto paired=[&](unsigned world,unsigned post){
        for(unsigned i=0;i<24;++i){
            tick(1,world,false);
            tick(2,post,false);
        }
    };
    // Fast posts do not compensate for a world above budget. Likewise
    // both ticks must fit as a pair and represent real highway updates.
    paired(29'000,9'000);
    paired(25'000,24'000);
    paired(23'000,17'000);
    for(unsigned i=0;i<16;++i)tick(1+i%2,21'000,true);
    assert(rate.fallbacks==0);
    // 23 ms is inside the absolute limit but over 8% slower than the
    // measured 20 ms baseline. Reject it, and require fresh headroom.
    for(unsigned i=0;i<16;++i)tick(1+i%2,23'000,true);
    assert(rate.fallbacks==1);
    for(unsigned i=0;i<300;++i)tick(1+i%2,20'000,false);
    paired(23'000,17'000);
    // The third late frame backs off. Finish the pending 1/2 pair
    // without starting a new full pair.
    for(unsigned i=0;i<4;++i)tick(1+i%2,36'000,true);
    assert(rate.fallbacks==2);
    tick(1,20'000,false);
    tick(2,20'000,false);
    rate=StageRate{};
    assert(!rate.promote(1,-1,true,true));
    assert(!rate.promote(2,0,true,true));
    assert(!rate.promote(2,30,true,true));
    assert(rate.promote(1,50,true,true));
    assert(rate.promote(2,70,true,true));
    assert(!rate.promote(2,90,true,true));
    assert(rate.promote(1,110,true,true));
    assert(!rate.promote(2,125,false,true)); // pause, menu or lock
    assert(!rate.promote(1,135,true,true));
    assert(!rate.promote(2,155,true,true));
    assert(rate.promote(1,175,true,true));
    assert(!rate.promote(7,195,true,true)); // natural full/reset
    assert(!rate.promote(0,215,true,true));
    assert(!rate.promote(2,235,true,true));
    assert(rate.promote(1,235,true,true) && rate.promote(2,235,true,true));
    assert(!rate.promote(1,235,true,true)); // stalled song clock
    assert(!rate.promote(1,205,true,true)); // seek
    assert(!rate.promote(1,850,true,true)); // load
    assert(!rate.promote(2,870,true,true));
    // One long gap in the trial window does not hide a scene that fits, two
    // do. Repeated failures wait 6, 12 and then 24 seconds.
    for(int spikes:{1,2}){
        rate=StageRate{};song=0;
        for(unsigned i=0;i<48;++i)
            tick(1+i%2,i>=20 && i<20+unsigned(spikes)?160'000:i%2?20'000:25'500,false);
        song+=20;
        assert(rate.promote(1,song,true)==(spikes==1));
    }
    rate=StageRate{};song=0;
    for(unsigned wait:{300u,600u,1200u,1200u}){
        paired(23'000,17'000);
        for(unsigned i=0;i<4;++i)tick(1+i%2,36'000,true);
        for(unsigned i=0;i<wait;++i)tick(1+i%2,20'000,false);
    }
    assert(rate.fallbacks==4);
    // Twenty good seconds clear that history.
    paired(23'000,17'000);
    for(unsigned i=0;i<1040;++i)tick(1+i%2,20'000,true);
    for(unsigned i=0;i<4;++i)tick(1+i%2,36'000,true);
    for(unsigned i=0;i<300;++i)tick(1+i%2,20'000,false);
    paired(23'000,17'000);
    tick(1,20'000,true);
    // Two ticks can see one song time after a long frame, or a slightly
    // corrected one. Neither restarts the window.
    rate=StageRate{};song=0;
    for(unsigned i=0;i<48;++i){
        song+=i%16==8?0:i%16==9?-3:20;
        assert(!rate.promote(1+i%2,song,true));
        rate.sample(16'700,!(i%2),false);
    }
    song+=20;
    assert(rate.promote(1,song,true) && !rate.interruptions);
    // At the full rate a lone hitch is forgiven once in five seconds. A
    // second one soon after, or a steadily heavier scene, still backs off.
    for(const bool soon:{false,true}){
        rate=StageRate{};song=0;
        paired(17'000,17'000);
        for(unsigned i=0;i<16;++i)tick(1+i%2,i==5?90'000:16'700,true);
        assert(rate.fallbacks==0);
        for(unsigned i=0;i<(soon?16u:336u);++i)tick(1+i%2,16'700,true);
        for(unsigned i=0;i<16;++i)tick(1+i%2,i==5?90'000:16'700,true);
        assert(rate.fallbacks==unsigned(soon));
    }
    std::puts("PASS TU5 stage pairs, world cost, highway throughput, cooldown, pause and reset");
    const auto trial=[](unsigned show=2,unsigned peak=23'000,unsigned drain=7){
        StageRate r;
        for(int i=1;i<=48;++i){
            const bool world=i%2;
            assert(!r.promote(world?1:2,i*24,true));
            r.sample(world?30'000:18'000,world,false,world?show:1,peak,i==48?drain:7);
        }
        return r;
    };
    assert(!trial(0).partialTrials);
    assert(!trial(1).partialTrials);
    assert(!trial(2,39'000).partialTrials);
    assert(!trial(2,23'000,8).partialTrials);
    rate=trial();
    assert(rate.partialTrials==1);
    song=48*24;
    for(int i=0;i<48;++i){
        const bool promote=(i%4)<2;
        const bool world=promote || !(i%2);
        song+=24;
        assert(rate.promote(1+i%2,song,true)==promote);
        rate.sample(world?27'000:18'000,world,promote,world?2:1,21'000,7);
    }
    assert(!rate.fallbacks);
    for(int why=0;why<4;++why){
        auto r=rate;
        assert(r.promote(1,song+24,true));
        r.sample(why==0?66'000:25'000,true,true,why==1?0:2,why==2?46'000:17'000,why==3?8:7);
        assert(r.fallbacks==1);
        assert(r.promote(2,song+48,true)); // finish the committed pair
        assert(!r.promote(1,song+72,true));
    }
    // Even a high rate of intermediate views cannot hide a drop in
    // fresh controls or animation ticks relative to the measured 24 ms.
    for(int i=0;i<24;++i){
        const bool promote=(i%4)<2;
        song+=27;
        assert(rate.promote(1+i%2,song,true)==promote);
        rate.sample(27'000,promote || !(i%2),promote,2,17'000,7);
    }
    assert(rate.fallbacks==1);
    rate=trial();
    assert(!rate.promote(1,0,false));
    assert(!rate.promote(1,53,true));
    assert(!rate.promote(2,78,true));
    std::puts("PASS paced venue trials, 3/4 cadence, audio, gaps, lock loss, throughput and pause");
}
