// SPDX-License-Identifier: BSD-3-Clause
// Adapted from ReXGlue 0.10.1 xboxkrnl_video.cpp, xam_video.cpp and xvideo.h,
// Copyright 2020-2022 Ben Vanik and Xenia contributors. Modified by Tom Clay, 2026.
// See ../vendor/rexglue/LICENSE.
#include "video.h"
#include "display_rect.h"
#include "../image/metadata.h"
#include "../image/xex.h"
#include <rex/ppc/context.h>
#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <stdexcept>
#if defined(__SWITCH2__)
#include <switch.h>
#include "src/Launcher/launcher_platform.h"
#endif

extern "C" REX_FUNC(__imp__MmAllocatePhysicalMemoryEx);

namespace band3::nx2 {
namespace {
// Match the fixed RGBA8888 application framebuffer created in switch2/main.cpp.
// These queries describe the virtual output, independently of GPU startup.
constexpr uint16_t width=1280, height=720;
constexpr uint32_t full_screen=(uint32_t(width)<<16)|height;
constexpr bool widescreen=width*3>=height*4;
constexpr bool hd=width>=1280 || height>=720;
struct Display {
    guestmem::Arena* arena{};
    float hz{};
};
Display display{};

void require_binding(uint8_t* base) {
    if(!display.arena || !base || display.arena->Base()!=base)
        throw std::runtime_error("Video query without active guest display");
}

// These service calls use mutable buffers in guest RAM. Exit before any
// write if a pointer aliases code, module metadata or host dispatch.
uint8_t* buffer(uint32_t address,size_t size) {
    auto* p=display.arena->Translate(address,size);
    const auto offset=guestmem::Offset(address);
    constexpr auto table=image::kImageBase+image::kImageSize;
    constexpr auto table_end=table+(image::kCodeSize+65536ull)/4*sizeof(PPCFunc*);
    auto overlaps=[&](size_t start,size_t end){return offset<end && offset+size>start;};
    if(!p || address%4 ||
       overlaps(image::kGuestHeader,image::kModuleVariable+guestmem::Arena::kPage) ||
       overlaps(image::kImageBase,image::kImageBase+0xc60000) ||
       overlaps(image::kImageBase+0xe60000,table_end))
        throw std::runtime_error("Invalid guest video buffer");
    return p;
}

uint32_t read32(const uint8_t* p) {
    return uint32_t(p[0])<<24 | uint32_t(p[1])<<16 | uint32_t(p[2])<<8 | p[3];
}
bool validSurface(uint32_t wh) {
    auto w=wh>>16,h=wh&0xffffu;
    return w && h && w<=8192 && h<=8192;
}

void be16(uint8_t* p,uint16_t value) {
    p[0]=uint8_t(value>>8);
    p[1]=uint8_t(value);
}
void be32(uint8_t* p,uint32_t value) {
    be16(p,uint16_t(value>>16));
    be16(p+2,uint16_t(value));
}
void mode(uint8_t* base,uint32_t address) {
    require_binding(base);
    auto* p=buffer(address,0x30); // X_VIDEO_MODE
    std::memset(p,0,0x30);
    be32(p,width);
    be32(p+4,height);
    be32(p+0x0c,widescreen);
    be32(p+0x10,hd);
    be32(p+0x14,std::bit_cast<uint32_t>(display.hz));
    be32(p+0x18,1); // NTSC, progressive
    be32(p+0x1c,0x4a);
    be32(p+0x20,1);
}
} // namespace

bool BindVideo(guestmem::Arena& arena,float nominal_hz) noexcept {
    if(display.arena || !arena.Base() || !std::isfinite(nominal_hz) || nominal_hz<0)
        return false;
#if defined(__SWITCH2__)
    if(nominal_hz==0)
        nominal_hz=float(band3::launcher::DisplayRefreshRate(nwindowGetDefault()));
#endif
    if(!std::isfinite(nominal_hz) || nominal_hz<=0)nominal_hz=60;
    display={&arena,std::clamp(nominal_hz,24.0f,240.0f)};
    outputRect={};
    return true;
}
void UnbindVideo() noexcept {display={};outputRect={};}

extern "C" REX_FUNC(__imp__VdQueryVideoMode) {
    mode(base,ctx.r3.u32);
}
extern "C" REX_FUNC(__imp__XGetVideoMode) {
    mode(base,ctx.r3.u32);
}
extern "C" REX_FUNC(__imp__VdQueryVideoFlags) {
    require_binding(base);
    ctx.r3.u64=(widescreen?1u:0u) | (width>=1024?2u:0u) | (width>=1920?4u:0u);
}
extern "C" REX_FUNC(__imp__VdGetCurrentDisplayInformation) {
    require_binding(base);
    auto* p=buffer(ctx.r3.u32,0x58); // X_DISPLAY_INFO
    std::memset(p,0,0x58);
    be16(p,width);
    be16(p+2,height);
    // X_D3DPRIVATE_SCALER_PARAMETERS, full source and destination rectangles.
    be32(p+0x10,width);
    be32(p+0x14,height);
    be32(p+0x18,width);
    be32(p+0x1c,height);
    be32(p+0x20,1);
    be32(p+0x30,1);
    be16(p+0x40,width/4);
    be16(p+0x42,height/4);
    be16(p+0x44,width/4);
    be16(p+0x46,height/4);
    be16(p+0x48,width);
    be16(p+0x4a,height);
    be32(p+0x4c,std::bit_cast<uint32_t>(display.hz));
    be16(p+0x56,width);
}
extern "C" REX_FUNC(__imp__VdGetCurrentDisplayGamma) {
    require_binding(base);
    auto* type=buffer(ctx.r3.u32,4);
    auto* power=buffer(ctx.r4.u32,4);
    if(type==power)throw std::runtime_error("Overlapping video gamma outputs");
    // ReXGlue's BT.709 guest profile. The guest only uses power for type 3.
    be32(type,2);
    be32(power,std::bit_cast<uint32_t>(2.22222233f));
}

extern "C" REX_FUNC(__imp__VdSetDisplayMode) {
    require_binding(base);
    // This D3D implementation sets bit 30 and optionally bit 27 (10-bit
    // RGB input). The CPU presenter always resolves to RGBA8 at 720p.
    // The swap handler checks the actual source format in the fetch.
    if(ctx.r3.u32 & ~0x48000000u)
        throw std::runtime_error("Unsupported output mode. Expected 720p RGB");
    ctx.r3.u64=0;
}

extern "C" REX_FUNC(__imp__VdCallGraphicsNotificationRoutines) {
    require_binding(base);
    // D3D sends packed big-endian u16 width/height pairs. No external
    // notification callbacks are registered on the local display.
    if(ctx.r3.u32!=1)throw std::runtime_error("Unknown graphics notification");
    const auto* args=buffer(ctx.r4.u32,8);
    if(!validSurface(read32(args)) || read32(args+4)!=full_screen)
        throw std::runtime_error("Unsupported graphics notification dimensions");
    ctx.r3.u64=0;
}

extern "C" REX_FUNC(__imp__VdInitializeScalerCommandBuffer) {
    require_binding(base);
    // D3D__SetupScaler packs width in the high half and height in the low
    // half. PresentScene already rasterizes normalized vertices across
    // the entire output, so a full-frame scale needs no extra PM4 work.
    DisplayRect next{ctx.r5.u32>>16,ctx.r5.u32&65535,ctx.r6.u32>>16,ctx.r6.u32&65535};
    if(ctx.r3.u32 || !validSurface(ctx.r7.u32) || ctx.r4.u32!=ctx.r7.u32 ||
       !next.width || !next.height || next.x+next.width>width || next.y+next.height>height)
        throw std::runtime_error("Unsupported scaler crop or output rectangle");
    // Arguments 11 and 12 are the low words in 8-byte parameter slots.
    const auto sp=ctx.r1.u32;
    if(sp>0xffffffffu-0x6f)throw std::runtime_error("Invalid scaler stack");
    const auto* args=buffer(sp,0x70);
    const auto dest=read32(args+0x64),count=read32(args+0x6c);
    // This title's D3D scratch array is 800 bytes and is copied using
    // the returned *word* count. Keep the complete span within the array.
    if(count>200)throw std::runtime_error("Oversized scaler command buffer");
    if(count){
        auto* out=buffer(dest,count*4);
        for(uint32_t i=0;i<count;++i)be32(out+4*i,0x80000000u); // PM4 type 2
    }
    outputRect=next;
    ctx.r3.u64=count;
}

extern "C" REX_FUNC(__imp__VdRetrainEDRAMWorker) {
    require_binding(base);
    // No EDRAM link exists for this software device. The title uses
    // worker mode zero to request hardware calibration before polling.
    if(ctx.r3.u32)throw std::runtime_error("Unknown EDRAM worker request");
    ctx.r3.u64=0;
}
extern "C" REX_FUNC(__imp__VdRetrainEDRAM) {
    require_binding(base);
    // D3D__TrainEDRAM first probes with an empty command cursor and zero
    // status. A zero result means there are no physical training batches.
    if(ctx.r5.u32!=4096 || ctx.r8.u32!=2048 ||
       read32(buffer(ctx.r4.u32,4)) || read32(buffer(ctx.r6.u32,4)))
        throw std::runtime_error("Unsupported EDRAM training batch");
    buffer(ctx.r7.u32,ctx.r8.u32);
    ctx.r3.u64=0;
}

extern "C" REX_FUNC(__imp__VdPersistDisplay) {
    require_binding(base);
    // The window owns the last presented pixels until the next frame.
    // The D3D teardown caller passes an empty request and immediately
    // frees the returned physical token with MmFreePhysicalMemory.
    if(ctx.r3.u32){
        auto* req=buffer(ctx.r3.u32,12);
        if(read32(req) || read32(req+4) || read32(req+8))
            throw std::runtime_error("Unsupported display persistence request");
    }
    if(ctx.r4.u32){
        auto* out=buffer(ctx.r4.u32,4);
        PPCContext alloc{};
        alloc.r3.u64=1;
        alloc.r4.u64=64;
        alloc.r5.u64=4; // the arena allocates a zeroed, RW physical page
        alloc.r6.u64=0;
        alloc.r7.u64=0xffffffffu;
        alloc.r8.u64=32;
        __imp__MmAllocatePhysicalMemoryEx(alloc,base);
        be32(out,alloc.r3.u32);
        if(!alloc.r3.u32){ctx.r3.u64=0;return;}
    }
    ctx.r3.u64=1;
}
} // namespace band3::nx2
