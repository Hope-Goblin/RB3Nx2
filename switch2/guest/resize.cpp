// SPDX-License-Identifier: GPL-2.0-only
// Fast path between TU5 DataArray::Resize's original allocation and free.
#include "../guestmem/exports.h"
#include <rex/ppc/context.h>
#include <bit>
#include <cstring>

namespace {
using B=uint8_t;
using U=uint32_t;
using band3::nx2::guestmem::ServiceBytes;
template<class T> T readBE(const B* p){
    T x;
    std::memcpy(&x,p,sizeof x);
    return std::byteswap(x);
}
template<class T> void storeBE(B* p,T x){
    x=std::byteswap(x);
    std::memcpy(p,&x,sizeof x);
}
// Compare translated addresses. Distinct guest pointers may be mirrors.
bool overlaps(const B* a,U n,const B* b,U m){
    return a<b+m && b<a+n;
}
}

// Called at 0x8274c260 after the new pointer is published. Returning false
// leaves all guest state untouched and the original loops run in full.
extern "C" bool nx2_resize_grow(PPCContext& c,B* base) noexcept {
    constexpr U frameBelow=208, frameBytes=frameBelow+184;
    const U sp=c.r31.u32,obj=c.r30.u32,oldBuf=c.r25.u32,newBuf=c.r3.u32;
    const U count=c.r28.u32,grown=c.r27.u32;
    if(!base || count<16 || count>=grown || c.r27.u64>0x7fff ||
       c.r11.u64!=count || c.r25.u64!=oldBuf || !obj || !oldBuf || !newBuf ||
       sp<frameBelow || sp!=c.r1.u32 || (sp&15) || ((obj|oldBuf|newBuf)&3))
        return false;
    const U bytes=count*8,total=grown*8;
    auto* header=ServiceBytes(base,obj,16);
    auto* from=ServiceBytes(base,oldBuf,bytes);
    auto* to=ServiceBytes(base,newBuf,total);
    auto* frame=ServiceBytes(base,sp-frameBelow,frameBytes);
    if(!header || !from || !to || !frame ||
       readBE<U>(header)!=newBuf || readBE<uint16_t>(header+8)!=count ||
       overlaps(from,bytes,to,total) || overlaps(header,16,from,bytes) ||
       overlaps(header,16,to,total) || overlaps(frame,frameBytes,header,16) ||
       overlaps(frame,frameBytes,from,bytes) || overlaps(frame,frameBytes,to,total))
        return false;

    // Each retained type with bit 0x10 increments its DataArray's +10
    // count once on copy and releases it once when its old node dies.
    // The cooperative guest cannot observe those transient increments.
    // Require a live count with enough headroom even if every node aliases
    // the same object. This covers repeated and self-referential arrays.
    // No referenced header may overlap the moving nodes or call frames.
    U lastRef=0;
    for(U i=0;i<bytes;i+=8){
        if(!(from[i+7]&0x10))continue;
        const U ref=readBE<U>(from+i);
        if(!ref || (ref&3))return false;
        auto* child=ref==obj?header:ServiceBytes(base,ref,16);
        if(!child || overlaps(child,16,from,bytes) || overlaps(child,16,to,total) ||
           overlaps(child,16,frame,frameBytes) ||
           (child!=header && overlaps(child,16,header,16)))return false;
        const U refs=readBE<uint16_t>(child+10);
        if(!refs || refs>0xffffu-count)return false;
        lastRef=oldBuf+i;
    }
    std::memcpy(to,from,bytes);
    std::memset(to+bytes,0,total-bytes);

    // Reproduce the last copy's progress slots and the saved registers
    // left by the last DataNode destructor and optional DataArray release.
    auto* stack=frame+frameBelow;
    storeBE(stack+80,count);
    storeBE(stack+84,newBuf+bytes-8);
    storeBE(stack-8,0x8274c2f0u);
    storeBE(stack-16,c.r31.u64);
    storeBE(stack-24,c.r30.u64);
    storeBE(stack-112,sp);
    if(lastRef){
        storeBE(stack-120,0x8274bbb8u);
        storeBE(stack-128,uint64_t(lastRef));
        storeBE(stack-208,sp-112);
    }
    // Resume at 0x8274c304. The guest still frees the old allocation,
    // clears its auxiliary field and commits the size in the same order.
    c.r3.u64=oldBuf+bytes-8;
    c.r4.u64=0;
    c.r10.u64=total;
    c.r11.u64=count;
    c.r12.u64=c.lr=0x8274c2f0;
    c.r26.u64=0;
    c.r28.u64=count;
    c.r29.u64=oldBuf+bytes;
    c.ctr.u64=0;
    c.cr0.compare<int32_t>(0,0,c.xer);
    c.cr6.compare<int32_t>(count,count,c.xer);
    return true;
}
