// SPDX-License-Identifier: GPL-2.0-only
// Adapt the existing slopband3 inverse MDCT to the NX2 guest mappings.
// The game owns the stream, packet order, windows, sample positions,
// mixing, transport and scoring. Native code handles two hot codebook
// operations and the transform on supported input.
#include "audio_mdct.h"
#include "vorbis_bits.h"
#include "menu_backdrop.h"
#include "worker_hooks.h"
#include "../guestmem/exports.h"
#include "src/Audio/vorbis_mdct.h"
#include <rex/ppc/context.h>
#include <array>
#include <bit>
#include <cstring>
#include <cstdlib>

REX_EXTERN(__imp__mdct_backward);
REX_EXTERN(__imp__decode_packed_entry_number);
REX_EXTERN(__imp__vorbis_book_decodev_add);
namespace band3::nx2 {
namespace {
using namespace band3::audio;
using guestmem::ServiceBytes;
using B=uint8_t;
using U=uint32_t;
struct Mdct {
    bool enabled{},mismatch{},busy[2]{};
    unsigned checks[14]{};
    uint64_t verified{},native{},fallback{};
    uint64_t additional{},largePolls{},musicReads{},largeReads{};
};
Mdct mdct{};
struct Codebooks {
    bool enabled{},checkedMask{},checking[2]{},mismatch{},checkAll{};
    uint64_t native[2]{},compared[2]{},fallback[2]{};
};
Codebooks books{};
// One set for the title and its cooperative workers, one for the song decoder
// that runs beside them. Keep large scratch storage off guest worker stacks.
// A nested call uses the original.
alignas(64) std::array<std::array<float,8192>,2> scratch{};
unsigned side(){return parallelGuest?1u:0u;}
U read(const B* p){
    U word;
    std::memcpy(&word,p,4);
    return std::byteswap(word);
}
bool match(B* base,U address,float value){
    auto* p=ServiceBytes(base,address,4);
    return p && read(p)==std::bit_cast<U>(value);
}
bool constants(B* base){
    return match(base,0x821cea40,kVorbisPi1_8) && match(base,0x821651f4,kVorbisPi2_8) &&
           match(base,0x821651f0,kVorbisPi3_8) && match(base,0x82075090,0.5f);
}
}
void ResetAudioMdct(bool enable){
    mdct={};mdct.enabled=enable;
    books={};books.enabled=enable;
#ifdef BAND3_NX2_FULL_HOST
    if(std::getenv("NX2_TEST_LEGACY_BOOKS"))books.enabled=false;
    books.checkAll=std::getenv("NX2_TEST_COMPARE_BOOKS")!=nullptr;
#endif
}
std::string AudioMdctSummary(){
    return std::string("Vorbis MDCT native ")+std::to_string(mdct.native)+
        ", compared "+std::to_string(mdct.verified)+", fallback "+std::to_string(mdct.fallback)+
        (mdct.mismatch?", disabled after mismatch":"")+
        ", "+MusicBufferSummary();
}
std::string MusicBufferSummary(){
    return "additional music transfers requested "+std::to_string(mdct.additional)+
        ", wide transfers "+std::to_string(mdct.largePolls)+
        ", 32 KiB reads "+std::to_string(mdct.largeReads)+"/"+std::to_string(mdct.musicReads)+
        ", codebook entries native "+std::to_string(books.native[0])+
        ", vectors native "+std::to_string(books.native[1])+
        ", book checks "+std::to_string(books.compared[0]+books.compared[1])+
        ", book fallback "+std::to_string(books.fallback[0]+books.fallback[1])+
        (books.mismatch?", codebook mismatch disabled native path":"");
}
namespace {
template<bool vector>
void codebook(PPCContext& ctx,B* base){
    const auto original=vector?__imp__vorbis_book_decodev_add:__imp__decode_packed_entry_number;
    // A checked vector must call the original packed-entry function too.
    if(books.checking[side()] || !books.enabled){original(ctx,base);return;}
    if(!books.checkedMask){
        books.checkedMask=true;
        if(!vorbis_bits::masks(ServiceBytes(base,0x82cadc98,33*4))){
            books.enabled=false;
            books.mismatch=true;
            original(ctx,base);
            return;
        }
    }
    if constexpr(vector)ctx.fpscr.disableFlushMode();
    vorbis_bits::Result result;
    auto map=[base](U p,U n){return ServiceBytes(base,p,n);};
    if(!vorbis_bits::decode<vector>(map,ctx.r3.u32,vector?ctx.r5.u32:ctx.r4.u32,
                                     ctx.r4.u32,ctx.r6.u32,result)){
        ++books.fallback[vector];
        original(ctx,base);
        return;
    }
    if(books.checkAll || books.compared[vector]<128){
        struct Guard {
            Guard(){books.checking[side()]=true;}
            ~Guard(){books.checking[side()]=false;}
        } guard;
        original(ctx,base);
        ++books.compared[vector];
        if(!result.matches(ctx.r3.u64)){
            books.mismatch=true;
            books.enabled=false;
        }
        return;
    }
    result.commit();
    ctx.r3.s64=result.value;
    ++books.native[vector];
}
}
REX_EXTERN(decode_packed_entry_number){codebook<false>(ctx,base);}
REX_EXTERN(vorbis_book_decodev_add){codebook<true>(ctx,base);}
namespace {
U musicChannels(B* base,U reader){
    if(!fastMenus || !reader || (reader&3))return 0;
    const auto* p=ServiceBytes(base,reader,48);
    if(!p)return 0;
    const U channels=read(p+40),rate=read(p+44);
    if(channels<4 || channels>32 || rate<32000 || rate>48000)return 0;
    return channels;
}
}
// A single music read is issued by a title poll. The original reader
// accepts a growing Ogg buffer and checks its 64 KiB high-water mark
// before requesting more. Keep menu streams and the header reads small.
extern "C" unsigned nx2_music_read_bytes(B* base,U reader) noexcept {
    if(activeBackdrop!=Backdrop::stage || !musicChannels(base,reader))return 16384;
    auto* p=ServiceBytes(base,reader,56);
    if(!p || read(p+52)!=3)return 16384;
    ++mdct.musicReads;
#ifdef BAND3_NX2_FULL_HOST
    static const bool small=std::getenv("NX2_TEST_NARROW_POLL") ||
        std::getenv("NX2_TEST_SMALL_BUFFER") || std::getenv("NX2_TEST_SHORT_READ");
    if(small)return 16384;
#endif
    ++mdct.largeReads;
    return 32768;
}
// Use the original vector::reserve at stream creation. At each append
// verify that every channel really has the larger allocation. Unrecognized
// rates, stereo menu streams and short allocations use the TU5 bound.
extern "C" int nx2_music_capacity(B* base,U reader,bool allocated) noexcept {
    const U channels=musicChannels(base,reader);
    if(!channels)return 4096;
#ifdef BAND3_NX2_FULL_HOST
    static const bool small=std::getenv("NX2_TEST_NARROW_POLL") || std::getenv("NX2_TEST_SMALL_BUFFER");
    if(small)return 4096;
#endif
    if(!allocated)return 8192;
    const auto* p=ServiceBytes(base,reader,296);
    if(!p)return 4096;
    const U table=read(p+288),last=read(p+292);
    if(!table || table&3 || last<table || last-table!=channels*12)return 4096;
    const auto* v=ServiceBytes(base,table,channels*12);
    if(!v)return 4096;
    for(U i=0;i<channels;++i,v+=12){
        const U data=read(v),end=read(v+4),limit=read(v+8);
        if(!data || (data|end|limit)&1 || end<data || limit<end ||
           limit-data<16384 || end-data>16384 || !ServiceBytes(base,data,16384))return 4096;
    }
    return 8192;
}
// A 2048-sample block covers just 42.7 ms at 48 kHz. Let the original
// reader hand off more complete chunks when already buffered. Each
// individual copy keeps all original space, seek and end checks.
extern "C" int nx2_music_limit(B* base,U reader,int taken) noexcept {
    if(taken<2048 || taken>=8192 || taken%2048 || activeBackdrop!=Backdrop::stage ||
       !musicChannels(base,reader))return 2048;
#ifdef BAND3_NX2_FULL_HOST
    static const bool original=std::getenv("NX2_TEST_NARROW_POLL")!=nullptr;
    if(original)return 2048;
#endif
    const int limit=nx2_music_capacity(base,reader,true);
    if(taken<limit)++mdct.additional;
    if(taken>=4096 && taken<limit)++mdct.largePolls;
    return limit;
}
REX_EXTERN(mdct_backward){
    auto fallback=[&]{++mdct.fallback;__imp__mdct_backward(ctx,base);};
    const U lookup=ctx.r3.u32,address=ctx.r4.u32;
    auto& values=scratch[side()];
    if(!mdct.enabled || mdct.busy[side()] || !address || !lookup || (address|lookup)&3 ||
       address!=ctx.r5.u32){fallback();return;}
    auto* l=ServiceBytes(base,lookup,20);
    if(!l || !constants(base)){fallback();return;}
    const U n=read(l),log=read(l+4);
    if(log<6 || log>13 || (1u<<log)!=n){fallback();return;}
    auto* buffer=ServiceBytes(base,address,n*4);
    auto table=[&](int offset,U bytes)->const B*{
        const U addr=read(l+offset);
        return addr && !(addr&3)?ServiceBytes(base,addr,bytes):nullptr;
    };
    VorbisMdctTables t{int(n),int(log),table(8,5*n),table(12,5*n),table(16,n)};
    if(!buffer || !VorbisMdctTablesValid(t)){fallback();return;}
    // Big-endian bit-reversal pairs are offsets from the midpoint.
    // Every index must leave room for both real and imaginary samples.
    for(U i=0;i<n;i+=4){
        if(read(t.bitrev+i)>n/2-2){fallback();return;}
    }
    struct Guard {
        Guard(){mdct.busy[side()]=true;}
        ~Guard(){mdct.busy[side()]=false;}
    } guard;
    U magnitude=0;
    for(U i=0;i<n/2;++i){
        const U v=read(buffer+4*i);
        values[i]=std::bit_cast<float>(v);
        magnitude|=v&0x7fffffffu;
    }
    ctx.fpscr.disableFlushMode();
    VorbisMdctBackward(t,values.data());
    // Validate real nonzero coefficient blocks separately at each block
    // size on every launch. Keep the guest output on all comparison calls.
    if(mdct.checks[log]<3){
        __imp__mdct_backward(ctx,base);
        for(U i=0;i<n;++i)if(read(buffer+4*i)!=std::bit_cast<U>(values[i])){
            mdct.enabled=false;
            mdct.mismatch=true;
            return;
        }
        ++mdct.verified;
        if(magnitude)++mdct.checks[log];
        return;
    }
    for(U i=0;i<n;++i){
        const U v=std::byteswap(std::bit_cast<U>(values[i]));
        std::memcpy(buffer+i*4,&v,4);
    }
    ++mdct.native;
}
}
