// SPDX-License-Identifier: BSD-3-Clause
// Register layout, context ABI and reset semantics adapted from ReXGlue
// 0.10.1 xma_decoder.cpp, xma_context.cpp and xboxkrnl_audio_xma.cpp.
// Copyright 2021-2022 Ben Vanik and Xenia contributors. Modified by
// Tom Clay, 2026. See ../vendor/rexglue/LICENSE.
#include "xma.h"
#include "xma_timing.h"
#include "../startup_log.h"
#include "../guestmem/exports.h"
#include <rex/ppc/context.h>
#include <rex/system/mmio_handler.h>
#include <array>
#include <bit>
#include <cstring>
#include <mutex>
#include <stdexcept>

namespace band3::nx2 {
namespace {
using U=uint32_t;
using B=uint8_t;
using rex::runtime::MMIOHandler;
constexpr U window=0x7fea0000,mask=0xffff0000;
constexpr U phys=0x00e00000, first=0xa0000000+phys;
constexpr U count=320,stride=64,size=count*stride;
constexpr U arrayReg=0x600,control=0x601,current=0x606,next=0x607;
constexpr U kick=0x650,disable=0x690,clear=0x6a0;
constexpr U invalid=0xc000000d,exhausted=0xc0000017;
static_assert(size%guestmem::Arena::kPage==0);
static_assert(phys+size<=0x00e80000);

std::mutex gate;
struct State {
    guestmem::Arena* arena{};
    MMIOHandler* mmio{};
    B* data{};
    std::array<bool,count> allocated{};
    std::array<bool,count> locked{};
    std::array<xmatime::Tail,count> pending{};
    bool loggedMute=false,loggedLost=false;
    std::array<U,0x100> regs{};
} device;

U read(const B* p){U word;std::memcpy(&word,p,4);return std::byteswap(word);}
void write(B* p,U word){word=std::byteswap(word);std::memcpy(p,&word,4);}
bool bound(B* base){return base && device.arena && base==device.arena->Base();}

U indexFor(U addr){
    if(!guestmem::ValidRange(addr,stride))return count;
    auto offset=guestmem::Offset(addr)-guestmem::kPhysicalBase-phys;
    return offset<size && !(offset%stride)?U(offset/stride):count;
}
void check(void* context,U addr){
    if(!device.arena || context!=device.mmio || (addr&3) ||
       addr<window+0x1800 || addr>=window+0x1c00)
        throw std::runtime_error("Invalid XMA register access");
}
bool group(U reg,U start){return reg>=start && reg<start+count/32;}
U mmioRead(void*,void* context,U address){
    std::lock_guard lock(gate);
    check(context,address);
    const U reg=(address-window)/4;
    auto& r=device.regs;
    if(reg==current){
        // The lock algorithm polls a rotating hardware context number.
        r[current-arrayReg]=r[next-arrayReg];
        r[next-arrayReg]=(r[next-arrayReg]+1)%count;
    }
    // XMA uses little-endian registers and big-endian memory descriptors.
    return std::byteswap(r[reg-arrayReg]);
}

void reset(B* p){
    // Only the validity flags and cursors reset. Preserve sizes, loop data,
    // buffer pointers, metadata, and error bits.
    write(p,read(p)&~0xf8300000u);
    write(p+4,read(p+4)&~0x80000000u);
    write(p+8,(read(p+8)&0xfc000000u)|32u);
    write(p+36,read(p+36)&~31u);
}
void mmioWrite(void*,void* context,U address,U raw){
    std::lock_guard lock(gate);
    check(context,address);
    const U reg=(address-window)/4,value=std::byteswap(raw);
    if(reg==control){
        // HAL uses 2 before the per-context lock pass and 3 at the end.
        if(value>3)throw std::runtime_error("Unsupported XMA control word");
    }else if(group(reg,kick) || group(reg,disable) || group(reg,clear)){
        const U action=group(reg,kick)?kick:group(reg,disable)?disable:clear;
        const U start=(reg-action)*32;
        // Stage the complete batch before changing ring memory or cursors.
        std::array<xmatime::Plan,32> plans{};
        if(action==kick){
            for(U bits=value;bits;bits&=bits-1){
                const auto i=start+std::countr_zero(bits);
                const auto* p=device.data+i*stride;
                if(!device.allocated[i])throw std::runtime_error("Unallocated XMA context");
                std::array<U,10> d{};
                for(U j=0;j<d.size();++j)d[j]=read(p+4*j);
                plans[i-start]=xmatime::prepare(*device.arena,d,device.pending[i],phys,size);
            }
        }
        for(U bits=value;bits;bits&=bits-1){
            const auto i=start+std::countr_zero(bits);
            auto* p=device.data+i*stride;
            if(action==clear){reset(p);device.pending[i]={};continue;}
            device.locked[i]=action==disable;
            auto& plan=plans[i-start];
            if(!plan.active)continue;
            if(!device.loggedMute){
                device.loggedMute=true;
                startupLog.note("XMA compressed streams muted. Following mixer timing with silent blocks");
            }
            if(plan.lost && !device.loggedLost){
                device.loggedLost=true;
                startupLog.note("Ended an XMA stream whose buffer was already freed");
            }
            for(U blocks=plan.mask;blocks;blocks&=blocks-1)
                std::memset(plan.ring+256*std::countr_zero(blocks),0,256);
            write(p,plan.flags);write(p+4,plan.config);write(p+8,plan.cursor);write(p+16,plan.stream);
            device.pending[i]=plan.tail;
        }
    }else{
        throw std::runtime_error("Unsupported XMA register write");
    }
    device.regs[reg-arrayReg]=value;
}
} // namespace

bool BindXma(guestmem::Arena& arena,MMIOHandler& mmio){
    std::lock_guard lock(gate);
    if(device.arena || !arena.Base())return false;
    for(U pos=0;pos<size;pos+=guestmem::Arena::kPage)
        if(arena.Translate(first+pos,1))return false;
    if(auto* old=mmio.LookupRange(window)){
        if(old->address!=window || old->size!=0x10000 || old->mask!=mask ||
           old->callback_context!=&mmio || old->read!=mmioRead || old->write!=mmioWrite)
            return false;
    }else if(!mmio.RegisterRange(window,mask,0x10000,&mmio,mmioRead,mmioWrite))return false;
    if(!arena.Commit(first,size))return false;
    device.arena=&arena;
    device.mmio=&mmio;
    device.data=arena.Translate(first,size);
    device.regs[arrayReg-arrayReg]=phys;
    device.regs[next-arrayReg]=1;
    return true;
}
void UnbindXma() noexcept{
    std::lock_guard lock(gate);
    if(device.arena)device.arena->Decommit(first,size);
    device={};
}

REX_EXTERN(__imp__XMACreateContext){
    std::lock_guard lock(gate);
    const U address=ctx.r3.u32;
    ctx.r3.u64=invalid;
    if(!bound(base) || (address&3))return;
    auto* p=guestmem::ServiceBytes(base,address,4);
    if(!p || (p>=device.data && p<device.data+size))return;
    for(U i=0;i<count;++i){
        if(device.allocated[i])continue;
        device.allocated[i]=true;
        device.locked[i]=false;
        std::memset(device.data+i*stride,0,stride);
        write(p,first+stride*i);
        ctx.r3.u64=0;
        return;
    }
    write(p,0);
    ctx.r3.u64=exhausted;
}

REX_EXTERN(__imp__XMAReleaseContext){
    std::lock_guard lock(gate);
    const auto i=indexFor(ctx.r3.u32);
    if(!bound(base) || i>=count || !device.allocated[i]){
        ctx.r3.u64=invalid;
        return;
    }
    device.allocated[i]=device.locked[i]=false;
    device.pending[i]={};
    std::memset(device.data+i*stride,0,stride);
    ctx.r3.u64=0;
}

REX_EXTERN(__imp__MmMapIoSpace){
    std::lock_guard lock(gate);
    // Map only an allocated XMA descriptor. The arena's physical view
    // aliases the same bytes as the original XMACreateContext pointer.
    const auto offset=ctx.r4.u32-phys;
    if(!bound(base) || ctx.r3.u32!=2 || ctx.r5.u32!=stride || ctx.r6.u32!=0x404 ||
       offset>=size || offset%stride || !device.allocated[offset/stride])
        throw std::runtime_error("Unsupported I/O mapping outside XMA contexts");
    ctx.r3.u64=first+offset;
}
} // namespace band3::nx2
