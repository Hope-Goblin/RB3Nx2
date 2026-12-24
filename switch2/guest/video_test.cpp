// SPDX-License-Identifier: GPL-2.0-only
// Link video.cpp, ../guestmem/arena.cpp and ../guestmem/exports.cpp with
// the ReXGlue 0.10.1 headers. No title data or live display is required.
#include "video.h"
#include "display_rect.h"
#include "../guestmem/arena.h"
#include "../guestmem/exports.h"
#include "../image/metadata.h"
#include "../image/xex.h"
#include <rex/ppc/context.h>
#include <array>
#include <bit>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>

extern "C" REX_FUNC(__imp__VdQueryVideoMode);
extern "C" REX_FUNC(__imp__XGetVideoMode);
extern "C" REX_FUNC(__imp__VdQueryVideoFlags);
extern "C" REX_FUNC(__imp__VdGetCurrentDisplayInformation);
extern "C" REX_FUNC(__imp__VdGetCurrentDisplayGamma);
extern "C" REX_FUNC(__imp__VdCallGraphicsNotificationRoutines);
extern "C" REX_FUNC(__imp__VdSetDisplayMode);
extern "C" REX_FUNC(__imp__VdInitializeScalerCommandBuffer);
extern "C" REX_FUNC(__imp__VdRetrainEDRAM);
extern "C" REX_FUNC(__imp__VdRetrainEDRAMWorker);
extern "C" REX_FUNC(__imp__VdPersistDisplay);
extern "C" REX_FUNC(__imp__MmFreePhysicalMemory);

namespace {
uint32_t read32(const uint8_t* p) {
    return uint32_t(p[0])<<24 | uint32_t(p[1])<<16 | uint32_t(p[2])<<8 | p[3];
}
void put(uint8_t* at,uint32_t value) {
    const auto swapped=std::byteswap(value);
    std::memcpy(at,&swapped,4);
}
template<size_t N>
void expect_words(const uint8_t* p,const std::array<uint32_t,N>& words) {
    assert(read32(p-4)==0xaaaaaaaa);
    for(auto word:words){
        assert(read32(p)==word);
        p+=4;
    }
    assert(read32(p)==0xaaaaaaaa);
}
template<class F>
void reject(F call) {
    try{call();}catch(const std::runtime_error&){return;}
    assert(false);
}
}

int main() {
    using namespace band3::nx2;
    guestmem::Arena arena;
    assert(!BindVideo(arena));
    assert(arena.Reserve());
    assert(!BindVideo(arena,-1));
    assert(!BindVideo(arena,std::numeric_limits<float>::quiet_NaN()));
    assert(!BindVideo(arena,std::numeric_limits<float>::infinity()));
    constexpr uint32_t address=0x71000000;
    assert(arena.Commit(address,4096));
    auto* const base=arena.Base();
    auto* const frame=arena.Translate(address,4096);
    assert(frame);
    PPCContext ctx{};
    reject([&]{__imp__VdQueryVideoFlags(ctx,base);});
    assert(BindVideo(arena));
    assert(!BindVideo(arena,120));
    reject([&]{__imp__VdQueryVideoFlags(ctx,base+1);});
    __imp__VdQueryVideoFlags(ctx,base);
    assert(ctx.r3.u64==3);
    for(auto query:{__imp__XGetVideoMode,__imp__VdQueryVideoMode}){
        std::memset(frame,0xaa,4096);
        ctx.r3.u64=address+4;
        query(ctx,base);
        assert(ctx.r3.u64==address+4);
        expect_words(frame+4,std::array<uint32_t,12>{
            1280,720,0,1,1,0x42700000,1,0x4a,1,0,0,0});
    }
    UnbindVideo();
    assert(BindVideo(arena,120));
    __imp__VdQueryVideoMode(ctx,base);
    assert(read32(frame+4+0x14)==0x42f00000);
    std::memset(frame,0xaa,4096);
    __imp__VdGetCurrentDisplayInformation(ctx,base);
    expect_words(frame+4,std::array<uint32_t,22>{
        0x050002d0,0,0,0,1280,720,1280,720,1,0,0,0,1,0,0,0,
        0x014000b4,0x014000b4,0x050002d0,0x42f00000,0,1280});
    std::memset(frame,0xaa,4096);
    ctx.r4.u64=address+8;
    __imp__VdGetCurrentDisplayGamma(ctx,base);
    expect_words(frame+4,std::array<uint32_t,2>{2,std::bit_cast<uint32_t>(2.22222233f)});

    std::memset(frame,0xaa,4096);
    for(uint32_t bad:{address+4,address+1,address+4096,0u,0xfffffffcu}){
        ctx.r4.u64=bad;
        reject([&]{__imp__VdGetCurrentDisplayGamma(ctx,base);});
        assert(read32(frame+4)==0xaaaaaaaa);
    }
    ctx.r3.u64=address+4092;
    reject([&]{__imp__VdGetCurrentDisplayInformation(ctx,base);});
    assert(read32(frame+4092)==0xaaaaaaaa);

    constexpr uint32_t table=image::kImageBase+image::kImageSize;
    for(auto bad:{image::kGuestHeader,image::kImageBase,table,table+0x10000000u}){
        assert(arena.Commit(bad,4096));
        ctx.r3.u64=bad;
        reject([&]{__imp__XGetVideoMode(ctx,base);});
    }
    assert(arena.Commit(image::kGuestHeader-4096,4096));
    ctx.r3.u64=image::kGuestHeader-4;
    reject([&]{__imp__VdQueryVideoMode(ctx,base);});
    assert(arena.CommitPhysical(0x1000,4096));
    ctx.r3.u64=0xa0001000;
    ctx.r4.u64=0xc0001000;
    reject([&]{__imp__VdGetCurrentDisplayGamma(ctx,base);});

    for(auto flags:{0x40000000u,0x48000000u}){
        ctx.r3.u64=flags;
        __imp__VdSetDisplayMode(ctx,base);
        assert(ctx.r3.u64==0);
    }
    for(auto flags:{0x40000002u,0x50000000u,0xffffffffu}){
        ctx.r3.u64=flags;
        reject([&]{__imp__VdSetDisplayMode(ctx,base);});
    }
    constexpr uint32_t output=0x050002d0;
    put(frame,output);
    put(frame+4,output);
    ctx.r3.u64=1;
    ctx.r4.u64=address;
    __imp__VdCallGraphicsNotificationRoutines(ctx,base);
    assert(ctx.r3.u64==0);
    reject([&]{__imp__VdCallGraphicsNotificationRoutines(ctx,base);});
    ctx.r3.u64=1;
    put(frame+4,0);
    reject([&]{__imp__VdCallGraphicsNotificationRoutines(ctx,base);});

    std::memset(frame,0xaa,4096);
    ctx.r1.u64=address;
    ctx.r3.u64=ctx.r5.u64=0;
    ctx.r4.u64=ctx.r6.u64=ctx.r7.u64=output;
    put(frame+0x64,address+192);
    put(frame+0x6c,200);
    __imp__VdInitializeScalerCommandBuffer(ctx,base);
    assert(ctx.r3.u64==200);
    std::array<uint32_t,200> commands;
    commands.fill(0x80000000u);
    expect_words(frame+192,commands);
    ctx.r3.u64=0;
    put(frame+192,0xcccccccc);
    put(frame+0x6c,201);
    reject([&]{__imp__VdInitializeScalerCommandBuffer(ctx,base);});
    assert(read32(frame+192)==0xcccccccc);
    put(frame+0x6c,200);
    for(auto bad:{table,table+0x10000000u,address+4092,address+1,0u}){
        put(frame+0x64,bad);
        reject([&]{__imp__VdInitializeScalerCommandBuffer(ctx,base);});
    }
    put(frame+0x64,address+192);
    ctx.r1.u64=0xffffffc0;
    reject([&]{__imp__VdInitializeScalerCommandBuffer(ctx,base);});
    ctx.r1.u64=address;
    ctx.r5.u64=0x00200012;ctx.r6.u64=0x04c002ac;
    __imp__VdInitializeScalerCommandBuffer(ctx,base);
    assert(ctx.r3.u32==200 && outputRect.x==32 && outputRect.y==18);
    assert(outputRect.width==1216 && outputRect.height==684);
    ctx.r3.u64=0;ctx.r5.u64=0x00410012;
    reject([&]{__imp__VdInitializeScalerCommandBuffer(ctx,base);});
    ctx.r5.u64=0;ctx.r6.u64=output;
    ctx.r4.u64=0x2800168;
    reject([&]{__imp__VdInitializeScalerCommandBuffer(ctx,base);});
    ctx.r7.u64=ctx.r4.u64;
    __imp__VdInitializeScalerCommandBuffer(ctx,base);
    assert(ctx.r3.u64==200);
    expect_words(frame+192,commands);

    ctx.r3.u64=1;
    reject([&]{__imp__VdRetrainEDRAMWorker(ctx,base);});
    ctx.r3.u64=0;
    __imp__VdRetrainEDRAMWorker(ctx,base);
    assert(ctx.r3.u64==0);
    std::memset(frame,0,4096);
    ctx.r4.u64=address+80;
    ctx.r5.u64=4096;
    ctx.r6.u64=address+84;
    ctx.r7.u64=address+96;
    ctx.r8.u64=2048;
    __imp__VdRetrainEDRAM(ctx,base);
    assert(ctx.r3.u64==0 && read32(frame+80)==0);
    ctx.r7.u64=address+3072;
    reject([&]{__imp__VdRetrainEDRAM(ctx,base);});
    ctx.r3.u64=address+184;
    ctx.r4.u64=address+160;
    __imp__VdPersistDisplay(ctx,base);
    assert(!ctx.r3.u64 && !read32(frame+160)); // no allocator
    assert(guestmem::Bind(arena));
    ctx.r3.u64=address+184;
    __imp__VdPersistDisplay(ctx,base);
    const auto token=read32(frame+160);
    assert(ctx.r3.u64==1 && token && !(token&31) && arena.Translate(token,64));
    ctx.r4.u64=token;
    __imp__MmFreePhysicalMemory(ctx,base);
    assert(!arena.Translate(token,1));
    guestmem::Unbind();
    UnbindVideo();
    reject([&]{__imp__VdQueryVideoFlags(ctx,base);});
    reject([&]{__imp__VdSetDisplayMode(ctx,base);});
    std::puts("PASS 11 video exports, 60/120 Hz, scaler PM4, EDRAM, physical release, bounds and aliases");
}
