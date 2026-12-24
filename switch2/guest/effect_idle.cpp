// SPDX-License-Identifier: GPL-2.0-only
// NX2 adaptation of slopband3's in-place audio effects in
// src/Hooks/audio_idle.cpp. Keep the XAPO parameter handover and all
// non-silent processing in the original TU5 code.
#include "effect_idle.h"
#include "progress.h"
#include "../guestmem/exports.h"
#include "src/Hooks/audio_idle.h"
#include <rex/ppc/context.h>
#include <bit>
#include <chrono>
#include <cstring>

REX_EXTERN(__imp__DSP__Synapse__Synapse__ProcessInPlace);
REX_EXTERN(__imp__EQEffect__Process);
REX_EXTERN(__imp__CompressionEffect__Process);
REX_EXTERN(__imp__DelayEffect__Process);

namespace band3::nx2 {
namespace {
using namespace band3::audio_idle;
using guestmem::ServiceBytes;
using U=uint32_t;
using B=uint8_t;
using Clock=std::chrono::steady_clock;
enum Effect:unsigned {Pitch,Eq,Compression,Delay};
constexpr U microphones=0x82e1218c;
constexpr std::array<U,12> words={0,8,12,16,20,24,32,36,48,44,52,56};
using State=std::array<U,words.size()>;
struct Entry {
    U self{},channels{};
    Effect kind{};
    bool bootPitch{};
    U history{},end{};
    Settle settle{};
    State left{};
    Clock::time_point last{};
};
// As with menu state, only the cooperative guest owner accesses this
// cache. The renderer and input threads never run guest effects.
std::array<Entry,64> cache{};
EffectStats counters{};
bool enabled=false;
U be(const B* p){
    U value;
    std::memcpy(&value,p,4);
    return std::byteswap(value);
}
bool noMic(B* base){
    auto* v=ServiceBytes(base,microphones,8);
    if(!v)return false;
    const U first=be(v),end=be(v+4);
    const auto shape=MicListShape(first,end);
    if(shape==MicList::kEmpty)return true;
    if(shape!=MicList::kEntries || (first&3))return false;
    auto* list=ServiceBytes(base,first,end-first);
    if(!list)return false;
    for(U i=0;i<end-first;i+=4){
        const auto mic=be(list+i);
        if(!mic)continue;
        auto* p=ServiceBytes(base,mic,10);
        if(!p || p[9])return false;
    }
    return true;
}
bool shortHistory(B* base,U self,Entry& entry){
    // TU5 Synapse owns a ring of floats. Require at least two rotations
    // in the observed second and keep the address, size and rate stable.
    const auto* p=ServiceBytes(base,self,112);
    if(!p || be(p+108)!=std::bit_cast<U>(48000.f))return false;
    const U first=be(p),last=be(p+4);
    if(!first || ((first|last)&3) || last<=first || last-first>4*(kSampleRate/2) ||
       last-first<16 || be(p+24)>=(last-first)/4 || !ServiceBytes(base,first,last-first))return false;
    if(!entry.history){entry.history=first;entry.end=last;}
    return entry.history==first && entry.end==last;
}
Entry& lookup(U self,Effect kind,U channels){
    const auto now=Clock::now();
    Entry* free=&cache.front();
    for(auto& entry:cache){
        if(entry.self==self && entry.kind==kind){
            free=&entry;
            break;
        }
        if(!entry.self || entry.last<free->last)free=&entry;
    }
    if(free->self!=self || free->kind!=kind || free->channels!=channels ||
       now-free->last>std::chrono::seconds(2)){
        *free={};
        free->kind=kind;free->self=self;free->channels=channels;
    }
    free->last=now;
    return *free;
}
State readState(const B* p){
    State v{};
    if(p)for(size_t i=0;i<words.size();++i)v[i]=be(p+words[i]);
    return v;
}
template<Effect Kind>
void process(PPCContext& c,B* base,void (*original)(PPCContext&,B*)){
    ++counters.calls[Kind];
    if(!enabled){original(c,base);return;}
    constexpr bool pitch=Kind==Pitch;
    const U self=c.r3.u32,frames=pitch?c.r4.u32:c.r5.u32;
    const U samples=pitch?c.r5.u32:c.r4.u32;
    const U channels=pitch?c.r7.u32:c.r6.u32;
    auto& entry=lookup(self,Kind,channels);
    auto fallback=[&]{
        ++counters.fallback;
        entry.settle={};
        entry.bootPitch=false;
        original(c,base);
    };
    if(!self || !samples || ((self|samples)&3) || !frames || frames>2048 ||
       !channels || channels>8 || (pitch && channels!=1)){fallback();return;}
    const size_t count=size_t(frames)*channels;
    auto* buffer=ServiceBytes(base,samples,4*count);
    auto* object=ServiceBytes(base,self,Kind==Compression?60:4);
    if(!buffer || !object || !noMic(base)){fallback();return;}
    if(!AllZero(buffer,count)){
        entry.settle={};
        entry.bootPitch=false;
        original(c,base);
        return;
    }
    if constexpr(pitch){
        // Only the first untouched mono Synapse send, while loading. Its
        // input history is 400 ms. Require a full second of exactly silent
        // input AND output. Any signal, tail, gap, invalid mapping or mic
        // permanently restores the usual five-second gate for this session.
        if(counters.calls[Pitch]==1 && progress.started && !progress.reported)
            entry.bootPitch=true;
        if(entry.bootPitch && (frames!=256 || !shortHistory(base,self,entry) ||
            (progress.reported && !entry.settle.Settled()))){
            entry.bootPitch=false;
            entry.settle={};
        }
    }
    const auto* params=Kind==Compression?object:nullptr;
    const auto before=readState(params);
    if constexpr(Kind==Compression)entry.settle.Recheck(before,entry.left);
    if(Skip(true,false,true,true,entry.settle)){
        // The in-place input already consists entirely of floating zeros.
        ++counters.skipped[Kind];
        return;
    }
    original(c,base);
    if constexpr(pitch){
        if(entry.bootPitch && !AllZero(buffer,count))entry.bootPitch=false;
    }
    const auto after=readState(params);
    entry.settle.Observe(AllQuiet(buffer,count) && before==after,frames);
    if constexpr(pitch){
        if(entry.bootPitch && entry.settle.quiet_frames>=kSampleRate)
            entry.settle.quiet_frames=kSettleFrames;
    }
    entry.left=after;
}
}
void ResetEffectIdle(bool enable){cache={};counters={};enabled=enable;}
EffectStats ReadEffectStats(){return counters;}
std::string EffectSummary(){
    std::string out=enabled?"Idle effects skipped/calls":"Idle effects off";
    if(enabled){
        constexpr const char* names[]={"pitch","EQ","compression","delay"};
        for(unsigned i=0;i<4;++i)
            out+=" "+std::string(names[i])+" "+std::to_string(counters.skipped[i])+"/"+std::to_string(counters.calls[i]);
        out+=" guarded "+std::to_string(counters.fallback);
    }
    return out;
}
REX_EXTERN(DSP__Synapse__Synapse__ProcessInPlace){
    process<Pitch>(ctx,base,__imp__DSP__Synapse__Synapse__ProcessInPlace);
}
REX_EXTERN(EQEffect__Process){process<Eq>(ctx,base,__imp__EQEffect__Process);}
REX_EXTERN(CompressionEffect__Process){process<Compression>(ctx,base,__imp__CompressionEffect__Process);}
REX_EXTERN(DelayEffect__Process){process<Delay>(ctx,base,__imp__DelayEffect__Process);}
}
