// SPDX-License-Identifier: GPL-2.0-only
// Host checks use the same arena, MMIO dispatcher and slopband3 processor
// as the ARM build. All commands and guest data are synthetic.
#include "ring.h"
#include "../guestmem/arena.h"
#include "src/Render/sync_gpu/sync_cp.h"
#include <rex/ppc/context.h>
#include <rex/system/mmio_handler.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <stdexcept>

extern "C" REX_FUNC(__imp__VdInitializeRingBuffer);
extern "C" REX_FUNC(__imp__VdEnableRingBufferRPtrWriteBack);
extern "C" REX_FUNC(__imp__VdSwap);
extern "C" REX_FUNC(__imp__VdInitializeEngines);
extern "C" REX_FUNC(__imp__VdShutdownEngines);
extern "C" REX_FUNC(__imp__VdIsHSIOTrainingSucceeded);
extern "C" REX_FUNC(__imp__VdGetSystemCommandBuffer);
extern "C" REX_FUNC(__imp__VdSetSystemCommandBufferGpuIdentifierAddress);
extern "C" REX_FUNC(__imp__VdEnableDisableClockGating);

namespace {
namespace gpu=band3::render::sync_gpu;
constexpr uint32_t ring=0x10000, wb=0x11000, indirect=0x12000, front=0x20000;
constexpr uint32_t stack=0x71000000, wptr=0x7fc80714;
constexpr uint32_t device=0x40010000;
unsigned swaps=0,interrupts=0;
unsigned blanks=0;
uint8_t* flip_word=nullptr;
bool swap(const gpu::SwapPacket& packet) {
    assert(packet.index==swaps && packet.magic==0x53574150 && packet.body.size()==4);
    assert(packet.frontbuffer_ptr==front && packet.width==1280 && packet.height==720);
    ++swaps;
    return true;
}
bool interrupt(uint32_t source,uint32_t cpu) {
    assert(source<=1 && cpu==2);
    assert(!band3::nx2::ServiceVblank());
    auto* mmio=rex::runtime::MMIOHandler::global_handler();
    uint32_t value=0;
    assert(mmio->CheckLoad(0x7fc86544,&value) && value==1);
    assert(mmio->CheckStore(0x7fc86110,0x12000));
    assert(mmio->CheckLoad(0x7fc86110,&value) && value==0x12000);
    bool recursive=false;
    try{mmio->CheckStore(wptr,6);}catch(const std::runtime_error&){recursive=true;}
    assert(recursive);
    if(source==1)++interrupts;
    else{
        ++blanks;
        if(flip_word)gpu::StoreBE32(flip_word,0);
    }
    return true;
}
template<class F>
void reject(F call) {
    try{call();}catch(const std::runtime_error&){return;}
    assert(false);
}
}

int main() {
    using namespace band3::nx2;
    using gpu::StoreBE32;
    using gpu::LoadBE32;
    guestmem::Arena arena;
    assert(arena.Reserve());
    assert(arena.CommitPhysical(ring,0x3000));
    assert(arena.CommitPhysical(front,1280*720*4));
    assert(arena.Commit(stack,4096));
    assert(arena.Commit(device,24576));
    auto* base=arena.Base();
    auto* commands=arena.TranslatePhysical(ring,4096);
    auto* pointers=arena.TranslatePhysical(wb,4096);
    auto* list=arena.TranslatePhysical(indirect,4096);
    auto* frame=arena.Translate(stack,4096);
    assert(commands && pointers && list && frame);
    auto mmio=rex::runtime::MMIOHandler::Install(base,base+guestmem::kPhysicalBase,
        base+guestmem::kArenaBytes,nullptr,nullptr,nullptr,nullptr);
    assert(mmio && BindRing(arena,*mmio,{swap,interrupt}));
    assert(!ServiceVblank());
    assert(!BindRing(arena,*mmio));
    PPCContext ctx{};
    __imp__VdIsHSIOTrainingSucceeded(ctx,base);
    assert(ctx.r3.u32==0);
    reject([&]{__imp__VdInitializeEngines(ctx,base);});
    ctx.r6.u64=stack;ctx.r7.u64=stack+4;
    __imp__VdInitializeEngines(ctx,base);
    assert(ctx.r3.u32==1);
    __imp__VdEnableDisableClockGating(ctx,base);
    assert(ctx.r3.u32==0);
    __imp__VdIsHSIOTrainingSucceeded(ctx,base);
    assert(ctx.r3.u32==1);
    ctx.r3.u64=stack+0x200;ctx.r4.u64=stack+0x204;
    std::memset(frame+0x200,0xcc,0xa0);
    reject([&]{__imp__VdGetSystemCommandBuffer(ctx,base);});
    assert(frame[0x204]==0xcc);
    ctx.r4.u64=stack+0x294;
    __imp__VdGetSystemCommandBuffer(ctx,base);
    assert(LoadBE32(frame+0x200)==0xbeef0000 && LoadBE32(frame+0x294)==0xbeef0001);
    assert(frame[0x290]==0 && frame[0x298]==0xcc);
    __imp__VdSetSystemCommandBufferGpuIdentifierAddress(ctx,base);
    ctx.r3.u64=stack+3;
    reject([&]{__imp__VdSetSystemCommandBufferGpuIdentifierAddress(ctx,base);});
    __imp__VdShutdownEngines(ctx,base);
    __imp__VdIsHSIOTrainingSucceeded(ctx,base);
    assert(ctx.r3.u32==0);
    __imp__VdInitializeEngines(ctx,base);
    auto initialize=[&]{
        ctx.r3.u64=ring;
        ctx.r4.u64=9; // 512 qwords, 1024 dwords
        __imp__VdInitializeRingBuffer(ctx,base);
        ctx.r3.u64=wb;
        ctx.r4.u64=6;
        __imp__VdEnableRingBufferRPtrWriteBack(ctx,base);
    };
    auto put=[&](uint32_t i,uint32_t word){StoreBE32(commands+4*i,word);};
    auto submit=[&](uint32_t index){assert(mmio->CheckStore(wptr,index));};
    reject([&]{submit(1);});
    ctx.r3.u64=ring;
    ctx.r4.u64=32;
    reject([&]{__imp__VdInitializeRingBuffer(ctx,base);});
    ctx.r4.u64=9;
    reject([&]{__imp__VdInitializeRingBuffer(ctx,base+4);});
    ctx.r3.u64=0x20000000u+ring;
    reject([&]{__imp__VdInitializeRingBuffer(ctx,base);});
    initialize();
    reject([&]{submit(1024);});
    reject([&]{mmio->CheckStore(wptr+1,0);});
    uint32_t result=0;
    assert(mmio->CheckStore(0x7fc80010,0x12345678));
    assert(mmio->CheckLoad(0x7fc80010,&result) && result==0x12345678);
    assert(mmio->CheckLoad(0x7fc80000+4*gpu::reg::D1MODE_VIEWPORT_SIZE,&result));
    assert(result==0x050002d0);
    put(0,0x40000000); // truncated type 1
    reject([&]{submit(2);});
    put(0,0xc0005800); // short EVENT_WRITE_SHD
    reject([&]{submit(2);});
    put(0,0xc0005a00); // short EVENT_WRITE_EXT
    reject([&]{submit(2);});
    assert(LoadBE32(pointers)==0);
    put(0,gpu::reg::RB_SAMPLE_COUNT_ADDR);put(1,wb+0x80);
    put(2,0xc0005b00);put(3,0);
    StoreBE32(pointers+0x90,0xfffffeed);
    StoreBE32(pointers+0x94,0xfffffeed);
    submit(4);
    assert(gpu::LoadHost32(pointers+0x80)==1000 && gpu::LoadHost32(pointers+0x90)==1000);
    initialize();

    put(0,0xc0025800); // EVENT_WRITE_SHD with 8-in-32 byte swap
    put(1,0);put(2,wb+4+2);put(3,0x1234abcd);
    put(4,0xc0005400);put(5,4); // interrupt, CPU 2
    submit(6);
    assert(LoadBE32(pointers)==6 && LoadBE32(pointers+4)==0x1234abcd && interrupts==1);
    submit(6);
    assert(interrupts==1);
    put(6,0xc0043c00); // WAIT_REG_MEM, satisfied by the fence
    put(7,0x13);put(8,wb+4+2);put(9,0x1234abcd);put(10,0xffffffff);put(11,1);
    put(12,0xc0013f00);put(13,indirect);put(14,3);
    StoreBE32(list,0xc0013d00); // indirect MEM_WRITE
    StoreBE32(list+4,wb+8+2);
    StoreBE32(list+8,0xabcd1234);
    submit(15);
    assert(LoadBE32(pointers)==15 && LoadBE32(pointers+8)==0xabcd1234);
    for(unsigned i=15;i<1022;++i)put(i,0x80000000);
    submit(1022);
    put(1022,0xc0025800);put(1023,0);put(0,wb+4+2);put(1,0xaabbccdd);
    submit(2);
    assert(LoadBE32(pointers)==2 && LoadBE32(pointers+4)==0xaabbccdd);

    // Verify the GPU fetch is converted from the +4 KiB biased CPU alias.
    constexpr uint32_t texture=0xe0000000+front-4096;
    ctx.r1.u64=stack;
    ctx.r3.u64=0xc0000000+ring+8;
    ctx.r4.u64=stack+0x100;
    ctx.r8.u64=stack+0x120;
    ctx.r9.u64=stack+0x124;
    ctx.r10.u64=stack+0x128;
    StoreBE32(frame+0x54,stack+0x12c);
    StoreBE32(frame+0x5c,stack+0x130);
    StoreBE32(frame+0x104,texture|6);
    StoreBE32(frame+0x108,(719<<13)|1279);
    StoreBE32(frame+0x120,texture);
    StoreBE32(frame+0x124,6);
    StoreBE32(frame+0x128,0);
    StoreBE32(frame+0x12c,1280);
    StoreBE32(frame+0x130,719);
    const auto old=LoadBE32(commands+8);
    reject([&]{__imp__VdSwap(ctx,base);});
    assert(LoadBE32(commands+8)==old);
    StoreBE32(frame+0x130,720);
    ctx.r3.u64=stack+0x200;
    reject([&]{__imp__VdSwap(ctx,base);});
    ctx.r3.u64=0xc0000000+ring+8;
    __imp__VdSwap(ctx,base);
    assert(swaps==0 && LoadBE32(pointers)==2);
    const auto* packet=commands+8;
    assert(LoadBE32(packet)==0x54800 && LoadBE32(packet+8)==(front|6));
    assert(LoadBE32(packet+28)==0xc0036400 && LoadBE32(packet+32)==0x53574150);
    for(unsigned i=12;i<64;++i)assert(LoadBE32(packet+4*i)==0x80000000);
    submit(66);
    assert(swaps==1 && LoadBE32(pointers)==66);

    // Exercise the guest's second path. A separate pool contains the
    // swap. Only the descriptor itself appears on the primary ring.
    constexpr uint32_t pool=0xe0000000+indirect-4096;
    auto* dev=arena.Translate(device,24576);
    assert(dev);
    StoreBE32(dev+15108,0xc0000000+ring);
    StoreBE32(dev+15112,1023);
    StoreBE32(dev+15116,pool);
    StoreBE32(dev+15120,pool+4092);
    StoreBE32(dev+48,pool-4);
    StoreBE32(dev+52,pool+1024);
    StoreBE32(list,0x12345678);
    StoreBE32(list+256,0x34567890);
    StoreBE32(list+4092,0x0badf00d);
    ctx.r3.u64=pool;
    reject([&]{__imp__VdSwap(ctx,base);}); // no registered device
    reject([&]{SetRingDevice(device+1);});
    reject([&]{SetRingDevice(device+8192);});
    SetRingDevice(device);
    StoreBE32(dev+15112,2047);
    reject([&]{__imp__VdSwap(ctx,base);}); // stale ring mask
    StoreBE32(dev+15112,1023);
    StoreBE32(dev+15108,0xc0000000+wb);
    reject([&]{__imp__VdSwap(ctx,base);}); // stale ring address
    StoreBE32(dev+15108,0xc0000000+ring);
    StoreBE32(dev+52,pool+244);
    reject([&]{__imp__VdSwap(ctx,base);}); // chunk too short
    StoreBE32(dev+52,pool+4092);
    StoreBE32(dev+48,pool+16);
    reject([&]{__imp__VdSwap(ctx,base);}); // stale cursor
    StoreBE32(dev+48,pool+4096-260);
    ctx.r3.u64=pool+4096-256;
    reject([&]{__imp__VdSwap(ctx,base);}); // overlaps guard
    assert(LoadBE32(list+4092)==0x0badf00d && LoadBE32(list)==0x12345678);
    ctx.r3.u64=pool;
    StoreBE32(dev+48,pool-4);
    __imp__VdSwap(ctx,base);
    assert(swaps==1 && std::memcmp(list,packet,256)==0 && LoadBE32(list+256)==0x34567890);
    put(66,0xc0013f00);put(67,indirect);put(68,64);
    submit(69);
    assert(swaps==2 && LoadBE32(pointers)==69);
    StoreBE32(dev+21768,60);
    StoreBE32(dev+16924,0x70001000);
    assert(!ServiceVblank()); // guest owns the display spinlock
    StoreBE32(dev+16924,0);
    assert(ServiceVblank() && blanks==1);
    StoreBE32(dev+10900,0xa0000000+wb);
    StoreBE32(dev+16916,1);
    flip_word=pointers+4;
    StoreBE32(flip_word,1);
    put(69,0xc0043c00);put(70,0x13);put(71,wb+4+2);
    put(72,0);put(73,0xffffffff);put(74,256);
    submit(75);
    assert(blanks==2 && !LoadBE32(flip_word) && LoadBE32(pointers)==75);
    flip_word=nullptr;
    SetRingDevice(0);
    assert(!ServiceVblank());
    reject([&]{__imp__VdSwap(ctx,base);});

    // Without a presenter, submission stops before advancing readback.
    UnbindRing();
    reject([&]{submit(66);});
    assert(BindRing(arena,*mmio));
    initialize();
    std::memmove(commands,packet,256);
    reject([&]{submit(64);});
    assert(swaps==2 && LoadBE32(pointers)==75);
    reject([&]{submit(64);});
    UnbindRing();
    assert(BindRing(arena,*mmio));
    initialize();
    put(0,0xc0043c00);put(1,0x13);put(2,wb+4+2);
    put(3,1);put(4,0xffffffff);put(5,1);
    reject([&]{submit(6);}); // blocked wait cannot run on the same worker
    assert(LoadBE32(pointers)==75);
    UnbindRing();
    assert(!ServiceVblank());
    // Exercise the real guest stack layout. Two cached refreshes and
    // one real swap can all reach the command processor in one batch.
    swaps=0;
    assert(BindRing(arena,*mmio,{swap,interrupt}));
    initialize();
    ctx.r1.u64=stack;ctx.r4.u64=stack+0x100;
    ctx.r8.u64=stack+0x120;ctx.r9.u64=stack+0x124;ctx.r10.u64=stack+0x128;
    ctx.lr=0x82865f00;
    StoreBE32(frame+472,0x827398b8);
    ctx.r3.u64=0xc0000000+ring;
    __imp__VdSwap(ctx,base);
    assert(LoadBE32(commands+28)==0xc0036400);
    StoreBE32(frame+472,0x8286c628);
    for(unsigned i=1;i<=2;++i){
        ctx.r3.u64=0xc0000000+ring+i*256;
        __imp__VdSwap(ctx,base);
        assert(LoadBE32(commands+i*256+28)==0xc0046400);
        assert(LoadBE32(commands+i*256+48)==0x52505431);
    }
    // The saved caller is not sufficient without the VdSwap return site.
    ctx.lr=0;
    ctx.r3.u64=0xc0000000+ring+3*256;
    __imp__VdSwap(ctx,base);
    assert(LoadBE32(commands+3*256+28)==0xc0036400);
    submit(192);
    assert(swaps==1 && LoadBE32(pointers)==192);
    // swap() compares its expected value against the CP sequence number.
    swaps=3;
    submit(256);
    assert(swaps==4 && LoadBE32(pointers)==256);
    UnbindRing();
    std::puts("Ring passed: IRQ MMIO, vblank, flip wait, fences, wrap, direct and indirect swaps, timeout refresh, bounds");
}
