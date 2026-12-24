// SPDX-License-Identifier: GPL-2.0-only
// Test the guest mapping and per-size validation. The upstream Vorbis
// tests independently compare the arithmetic with reference output.
#include "guest/audio_mdct.h"
#include "guest/menu_backdrop.h"
#include "guestmem/exports.h"
#include "src/Audio/vorbis_mdct.h"
#include <rex/ppc/context.h>
#include <array>
#include <cassert>
#include <bit>
#include <cstdio>
#include <cstring>
#ifdef NDEBUG
#error Enable assertions for this test
#endif
using namespace band3::nx2;
using namespace band3::audio;
using U=uint32_t;
using B=uint8_t;
namespace {
constexpr U lookup=128,trig=2048,quarter=4096,indices=6144,buffer=8192;
std::array<B,98304> mapped{};
unsigned calls{},size=64;
bool compare=true,corrupt=false;
void put(U p,U value){
    const U raw=std::byteswap(value);
    std::memcpy(mapped.data()+p,&raw,4);
}
void store(U p,float v){put(p,std::bit_cast<U>(v));}
float sample(U p){
    U v;
    std::memcpy(&v,mapped.data()+p,4);
    return std::bit_cast<float>(std::byteswap(v));
}
void tables(){
    put(lookup,size);put(lookup+4,std::countr_zero(size));
    put(lookup+8,trig);put(lookup+12,quarter);put(lookup+16,indices);
    for(U i=0;i<size*5;i+=4){
        store(trig+i,0.25f);store(quarter+i,-0.25f);
    }
    for(U i=0;i<size/4;++i)put(indices+4*i,i*2);
    store(0,kVorbisPi1_8);store(4,kVorbisPi2_8);store(8,kVorbisPi3_8);store(12,.5f);
}
}
namespace band3::nx2::guestmem {
B* ServiceBytes(B* b,U p,size_t n){
    if(b!=mapped.data())return nullptr;
    switch(p){
    case 0x821cea40:p=0;break;
    case 0x821651f4:p=4;break;
    case 0x821651f0:p=8;break;
    case 0x82075090:p=12;break;
    }
    return p<mapped.size() && n<=mapped.size()-p?b+p:nullptr;
}
}
REX_EXTERN(mdct_backward);
REX_EXTERN(__imp__mdct_backward){
    ++calls;
    if(!compare)return;
    float out[128]{};
    for(U i=0;i<size/2;++i)out[i]=sample(buffer+4*i);
    VorbisMdctBackward({int(size),std::countr_zero(size),base+trig,base+quarter,base+indices},out);
    for(U i=0;i<size;++i)store(buffer+4*i,out[i]);
    if(corrupt)store(buffer,42.f);
}
extern "C" int nx2_music_limit(B*,U,int) noexcept;
extern "C" int nx2_music_capacity(B*,U,bool) noexcept;
extern "C" unsigned nx2_music_read_bytes(B*,U) noexcept;
int main(){
    auto limit=[](U p=lookup,int n=2048){return nx2_music_limit(mapped.data(),p,n);};
    put(lookup+40,12);put(lookup+44,48000);
    assert(limit()==2048);
    activeBackdrop=Backdrop::stage;
    assert(limit()==4096 && limit(lookup,2047)==2048 && limit(lookup,2049)==2048);
    assert(limit(0)==2048 && limit(lookup+1)==2048 && limit(0xfffffffc)==2048);
    fastMenus=false;assert(limit()==2048);fastMenus=true;
    put(lookup+44,28000);assert(limit()==2048);
    put(lookup+44,44100);assert(limit()==4096);
    put(lookup+40,2);assert(limit()==2048);
    auto capacity=[](bool allocated=true){return nx2_music_capacity(mapped.data(),lookup,allocated);};
    assert(capacity(false)==4096);
    put(lookup+40,4);assert(capacity(false)==8192 && capacity()==4096);
    assert(nx2_music_read_bytes(mapped.data(),lookup)==16384);
    put(lookup+52,3);assert(nx2_music_read_bytes(mapped.data(),lookup)==32768);
    activeBackdrop=Backdrop::library;
    assert(nx2_music_read_bytes(mapped.data(),lookup)==16384);
    activeBackdrop=Backdrop::stage;
    put(lookup+52,4);assert(nx2_music_read_bytes(mapped.data(),lookup)==16384);
    put(lookup+288,512);put(lookup+292,512+4*12);
    for(U i=0;i<4;++i){
        const U first=16384*(i+1),p=512+12*i;
        put(p,first);put(p+4,first+6000);put(p+8,first+16384);
    }
    assert(capacity()==8192 && limit()==8192 && limit(lookup,6144)==8192);
    assert(limit(lookup,8192)==2048 && limit(lookup,6145)==2048);
    put(556,65536+8192);assert(capacity()==4096 && limit()==4096);
    put(556,65536+16384);assert(capacity()==8192);
    put(552,65535);assert(capacity()==4096);
    put(552,65536);put(lookup+292,512+3*12);assert(capacity()==4096);
    put(lookup+292,512+4*12);assert(capacity()==8192);
    fastMenus=false;assert(capacity(false)==4096 && capacity()==4096);
    fastMenus=true;
    activeBackdrop=Backdrop::off;
    puts("PASS music ring capacity, channel bounds, partial transfers, menu, animated and unmapped paths");
    PPCContext c{};
    c.r3.u64=lookup;c.r4.u64=c.r5.u64=buffer;
    auto run=[&](bool signal=true){
        for(U i=0;i<size;++i)store(buffer+4*i,signal?float(i+1)*0.003f:0.f);
        mdct_backward(c,mapped.data());
    };
    ResetAudioMdct(true);
    tables();
    run(false);run(false);run(false);run(false);run();run();run();
    assert(calls==7);
    auto expected=mapped;
    run();assert(calls==7 && expected==mapped);
    size=128;tables();
    run();run();run();run();
    assert(calls==10);
    compare=false;
    put(indices+124,63);run();
    tables();put(lookup+12,UINT32_MAX-3);run();
    tables();store(8,1.0f);run();
    tables();c.r5.u64=buffer+4;run();
    tables();c.r5.u64=buffer;put(lookup+4,30);run();
    assert(calls==15);
    tables();ResetAudioMdct(true);compare=true;corrupt=true;
    run();assert(calls==16 && sample(buffer)==42.f);
    assert(AudioMdctSummary().find("disabled after mismatch")!=std::string::npos);
    corrupt=false;run();run();run();run();assert(calls==20);
    ResetAudioMdct(false);run();assert(calls==21);
    puts("PASS MDCT validation, silence, separate block sizes, fallback, mismatch and restart");
}
