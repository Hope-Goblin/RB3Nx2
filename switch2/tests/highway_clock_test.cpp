// SPDX-License-Identifier: GPL-2.0-only
#include "../guest/highway_clock.h"
#include <cassert>
#include <cstdio>
#include <limits>

using band3::nx2::HighwayClock;
using Sample=HighwayClock::Sample;
constexpr int64_t tick=HighwayClock::period, start=1'000'000;

// Both clip-space terms come from the same camera scrolling along Y.
// The capture may predate presentation, especially on venue ticks.
static Sample sample(int64_t wall,int64_t age=3'000,int64_t jitter=0,
                     uint32_t camera=42,float speed=8.f){
    const auto current=wall+jitter;
    const auto captured=current-age;
    const auto distance=float(double(captured)*1.e-6*speed);
    return {wall,captured,current,camera,speed,3.f-.75f*distance,
            5.f-distance,.75f,1.f};
}

static HighwayClock warm(){
    HighwayClock clock;
    assert(!clock.update(sample(start-2*tick),0));
    assert(!clock.update(sample(start-tick),0));
    assert(clock.update(sample(start),0));
    assert(clock.visual==start-tick && clock.slot==start);
    return clock;
}

static void alternating(unsigned extras){
    auto clock=warm();
    int64_t wall=start;
    for(unsigned pair=0;pair<90;++pair){
        for(unsigned phase=0;phase<2;++phase){
            const unsigned inserted=phase?0:extras;
            wall+=phase?tick-6'000:(inserted+1)*tick+6'000;
            const auto s=sample(wall,phase?3'000:12'000);
            const auto last=clock.visual;
            assert(clock.update(s,inserted));
            assert(clock.slot>=wall && clock.slot<=wall+tick);
            assert(clock.visual==s.captured+clock.source+clock.correction);
            // After acquiring the phase, every interval (even following
            // one or two intermediate images) should land on a fresh slot.
            if(pair)assert(clock.visual-(last+inserted*tick)==tick);
        }
    }
}

int main(){
    alternating(0);
    alternating(1);
    alternating(2);
    alternating(3);
    std::puts("PASS highway warmup, alternating venue and post, one to three intermediate frames");
    auto clock=warm();
    // An unexpectedly early capture must never rewind a frame already
    // presented. A grossly overfilled queue should lose lock.
    const auto shown=clock.visual+tick;
    assert(clock.update(sample(start+tick/2),1));
    assert(clock.visual>=shown);
    assert(!clock.update(sample(start+tick),4));
    assert(!clock.stable);
    clock=warm();
    for(int n=1;n<=120;++n){
        auto s=sample(start+n*tick,3'000,n%2?5'000:-5'000);
        const auto last=clock.visual;
        assert(clock.update(s,0));
        assert(std::abs(clock.visual-last-tick)<1'500);
        assert(std::abs(clock.visual-(s.wall-tick))<1'000);
    }
    std::puts("PASS FIFO nonreversal, correction limit and audio block jitter");

    // The display is regular, but preparation alternates between short
    // and expensive world ticks. After learning this, follow the song.
    clock=warm();
    int64_t wall=start;
    for(int i=0;i<240;++i){
        wall+=44'000;
        const auto lag=i%2?6'000:-6'000;
        const auto prev=clock.visual;
        assert(clock.update(sample(wall-lag,37'000,lag),i%3==0?1:0));
        clock.submitted(wall+21'000);
        if(i>110){
            assert(clock.mix==16);
            assert(clock.visual-prev==44'000);
        }
    }
    // Frame times now match CPU preparation while the song clock is
    // quantized. The normal filter must take over again.
    for(int i=0;i<200;++i){
        wall+=tick;
        const auto prev=clock.visual;
        assert(clock.update(sample(wall,5'000,i%2?4'000:-4'000),0));
        assert(clock.visual>=prev);
        clock.submitted(wall+5'000);
        if(i>100){
            assert(clock.mix==0);
            assert(std::abs(clock.visual-prev-tick)<1'500);
        }
    }
    assert(!clock.update(sample(wall+300'000),0));
    assert(!clock.update(sample(wall+300'000+tick),0));
    assert(clock.mix==0 && clock.advantage==0);
    std::puts("PASS stable display feedback, return to filtered motion and idle reset");

    const auto next=start+tick;
    auto rejected=[](Sample s){
        auto c=warm();
        assert(!c.update(s,0));
        assert(c.stable==0);
    };
    rejected(sample(next,3'000,0,0));
    rejected(sample(next,3'000,0,43));
    rejected(sample(next,3'000,0,42,10.f));
    auto fly=sample(next);
    fly.y+=.2f;
    rejected(fly);
    fly=sample(next);
    fly.w+=.15f;
    rejected(fly);
    fly=sample(next);
    fly.dy+=.001f;
    rejected(fly);
    fly=sample(next);
    fly.y=std::numeric_limits<float>::quiet_NaN();
    rejected(fly);
    clock=warm();
    for(int n=1;n<=3;++n)
        assert(clock.update(sample(start+n*tick,3'000,0,43,10.f),0)==(n==3));
    std::puts("PASS camera and speed changes, fly-in, nonfinite matrix and reacquisition");

    rejected(sample(start));                  // frozen wall time
    rejected(sample(next,3'000,-tick));       // paused song
    rejected(sample(next,3'000+tick));        // reused capture
    rejected(sample(next,-1));                // future capture
    rejected(sample(next,3'000,-500'000));    // backward seek
    rejected(sample(next,3'000,500'000));     // forward seek
    rejected(sample(next,3'000,100'000));     // clock discontinuity
    rejected(sample(start+200'001));          // rendering stopped
    clock={};
    for(int n=0;n<4;++n)assert(!clock.update(sample(-5*tick+n*tick),0));
    assert(clock.stable==0);
    std::puts("PASS frozen clocks, stale capture, seek, discontinuity, stall and count-in");
}
