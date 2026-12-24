// SPDX-License-Identifier: GPL-2.0-only
#include "guest/effect_idle.h"
#include "guest/progress.h"
#include "guestmem/exports.h"
#include <rex/ppc/context.h>
#include <array>
#include <bit>
#include <cassert>
#include <cstdio>
#include <cstring>
#ifdef NDEBUG
#error Enable assertions for this test
#endif
using namespace band3::nx2;
using B=uint8_t;
using U=uint32_t;
namespace {
std::array<B,40000> mapped{};
constexpr U samples=0x4000,self=0x2200,mic=0x840,external=0x82e1218c;
unsigned calls{};
bool tail{},changing{};
void put(U p,U x){
    auto v=std::byteswap(x);
    memcpy(mapped.data()+p,&v,4);
}
void effect(){
    ++calls;
    if(tail)put(samples,0x33800001);
    if(changing)put(self+56,calls);
}
}
namespace band3::nx2::guestmem {
B* ServiceBytes(B* b,U p,size_t n){
    if(p==external && n==8)return mapped.data()+32;
    return b==mapped.data() && p && p<mapped.size() && n<=mapped.size()-p?b+p:nullptr;
}
}
REX_EXTERN(DSP__Synapse__Synapse__ProcessInPlace);
REX_EXTERN(EQEffect__Process);
REX_EXTERN(CompressionEffect__Process);
REX_EXTERN(DelayEffect__Process);
REX_EXTERN(__imp__DSP__Synapse__Synapse__ProcessInPlace){effect();}
REX_EXTERN(__imp__EQEffect__Process){effect();}
REX_EXTERN(__imp__CompressionEffect__Process){effect();}
REX_EXTERN(__imp__DelayEffect__Process){effect();}
int main(){
    PPCContext c{};
    PPCFunc* hooks[]={DSP__Synapse__Synapse__ProcessInPlace,EQEffect__Process,
                      CompressionEffect__Process,DelayEffect__Process};
    for(unsigned i=0;i<4;++i){
        ResetEffectIdle(true);calls=0;mapped.fill(0);
        c.r3.u64=self;c.r4.u64=i?samples:256;c.r5.u64=i?256:samples;
        c.r6.u64=2;c.r7.u64=1;
        auto run=[&](unsigned n){while(n--)hooks[i](c,mapped.data());};
        run(938);
        assert(calls==938);
        run(300);
        assert(calls==938 && ReadEffectStats().skipped[i]==300);
        put(samples,i?0x80000000:0);run(1);
        assert(calls==938);
        // A nonzero or nonfinite last sample reaches the original.
        put(samples+(i?511:255)*4,0x7fc00000);run(1);
        put(samples+(i?511:255)*4,0);run(1);
        assert(calls==940);
        tail=true;
        for(int j=0;j<980;++j){put(samples,0);run(1);}
        tail=false;put(samples,0);run(940);assert(calls==2858);
        put(32,0x700);put(36,0x704);put(0x700,mic);mapped[mic+9]=1;
        run(940);assert(calls==3798);
        mapped[mic+9]=0;run(940);assert(calls==4736);
        put(0x700,UINT32_MAX);run(1);assert(calls==4737);
        put(36,0x6fc);run(1);assert(calls==4738);
        put(32,0);put(36,0);
        if(i==2){
            changing=true;run(970);assert(calls==5708);
            changing=false;run(940);assert(calls==6646);
            put(self+12,7);run(1);assert(calls==6647);
        }
        c.r3.u64=self+128;
        const U before=calls;run(940);assert(calls==before+938);
        if(!i)c.r7.u64=2;else c.r6.u64=9;
        run(1);assert(calls==before+939);
        if(!i)c.r7.u64=1;else c.r6.u64=2;
        c.r4.u64=UINT32_MAX;run(1);assert(calls==before+940);
        ResetEffectIdle(false);run(1200);assert(calls==before+2140);
    }
    // Shorter boot gate only applies to the very first silent mono send.
    auto pitch=[&](unsigned n){while(n--)hooks[0](c,mapped.data());};
    auto boot=[&]{
        progress.begin();ResetEffectIdle(true);calls=0;mapped.fill(0);
        c.r3.u64=self;c.r4.u64=256;c.r5.u64=samples;c.r7.u64=1;
        put(self,0x5000);put(self+4,0x7400);put(self+108,std::bit_cast<U>(48000.f));
    };
    boot();pitch(188);assert(calls==188);pitch(100);assert(calls==188);
    progress.reported=true;pitch(200);assert(calls==188);
    put(samples,1);pitch(1);put(samples,0);pitch(950);assert(calls==188+1+938);
    boot();pitch(100);progress.reported=true;pitch(950);assert(calls==100+938);
    boot();pitch(100);tail=true;pitch(1);tail=false;put(samples,0);pitch(950);
    assert(calls==101+938);
    boot();pitch(190);c.r3.u64=self+4;pitch(950);assert(calls==188+938);
    boot();put(32,0x700);put(36,0x704);put(0x700,mic);mapped[mic+9]=1;
    pitch(1);mapped[mic+9]=0;pitch(950);assert(calls==1+938);
    boot();c.r4.u64=128;pitch(2);c.r4.u64=256;pitch(950);assert(calls==939);
    boot();put(self+108,0);pitch(950);assert(calls==938);
    boot();put(self+4,0xfffffffc);pitch(950);assert(calls==938);
    boot();put(self+24,0xffff);pitch(950);assert(calls==938);
    boot();pitch(200);put(self,0x5800);pitch(950);assert(calls==188+938);
    puts("PASS four idle effects, silent mono boot, five-second gate, microphone states, quiet tails, active samples, state changes and remap");
}
