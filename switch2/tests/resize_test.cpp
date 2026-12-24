// SPDX-License-Identifier: GPL-2.0-only
// Standalone C++23 test. Link guest/resize.cpp and guestmem/arena.cpp.
#include "guestmem/exports.h"
#include <rex/ppc/context.h>
#include <bit>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

using U=uint32_t;
using B=uint8_t;
using namespace band3::nx2;
static guestmem::Arena arena;
namespace band3::nx2::guestmem {
B* ServiceBytes(B* base,U addr,size_t n){
    return base==arena.Base()?arena.Translate(addr,n):nullptr;
}
}
extern "C" bool nx2_resize_grow(PPCContext&,B*) noexcept;
static constexpr U obj=0x40000000, child=obj+64, sp=obj+0x800;
static constexpr U src=obj+0x1000,dst=src+0x40000,span=0x81000;
static B* at(U addr,U n=1){
    auto* p=arena.Translate(addr,n);
    assert(p);return p;
}
template<class T> static T get(U addr){
    T v;
    std::memcpy(&v,at(addr,sizeof v),sizeof v);
    return std::byteswap(v);
}
template<class T> static void put(U addr,T value){
    const auto v=std::byteswap(value);
    std::memcpy(at(addr,sizeof v),&v,sizeof v);
}
// Set up the point just after the guest allocator published its new buffer.
static PPCContext setup(U count,U grown,unsigned mode){
    std::memset(at(obj,span),0xa5,span);
    put(obj,dst);put<uint16_t>(obj+8,count);
    put<uint16_t>(obj+10,count+1);put<uint16_t>(child+10,count+1);
    for(U i=0;i<count;++i){
        const bool ref=mode==1 || mode==2 || (mode==3 && i%3);
        const U value=ref?(mode==2 || (mode==3 && i%2)?obj:child):0x76543210u+i;
        put(src+i*8,value);
        put(src+i*8+4,ref?0x10u+i%7:0x02u);
    }
    PPCContext c{};
    c.r31.u64=c.r1.u64=sp;c.r30.u64=obj;
    c.r3.u64=dst;c.r4.u64=0x8f;
    c.r25.u64=src;c.r27.u64=grown;
    c.r11.u64=count;c.r28.u64=count<grown?count:grown;
    c.r26.u64=c.r29.u64=c.ctr.u64=0x12345678;
    c.lr=0x8274c248;c.xer.so=1;
    return c;
}
// Model TU5 node copies and releases in original order. Every retained
// array must stay live throughout the operation, including the owner.
static void reference(PPCContext& c){
    const U n=c.r28.u32,m=c.r27.u32;
    for(U i=0;i<n;++i){
        const U target=dst+i*8,value=get<U>(src+i*8),type=get<U>(src+i*8+4);
        put(sp+80,i+1);put(sp+84,target);
        put(target,value);put(target+4,type);
        if(type&0x10)put<uint16_t>(value+10,get<uint16_t>(value+10)+1);
    }
    for(U i=n;i<m;++i)put<uint64_t>(dst+i*8,0);
    for(U i=0;i<n;++i){
        const U addr=src+i*8;
        put(sp-8,0x8274c2f0u);put(sp-16,c.r31.u64);put(sp-24,c.r30.u64);put(sp-112,sp);
        if(get<U>(addr+4)&0x10){
            put(sp-120,0x8274bbb8u);put<uint64_t>(sp-128,addr);put(sp-208,sp-112);
            const U refs=get<U>(addr)+10;
            assert(get<uint16_t>(refs)>1);
            put<uint16_t>(refs,get<uint16_t>(refs)-1);
        }
    }
    c.r3.u64=src+8*(n-1);c.r4.u64=0;c.r10.u64=m*8;c.r11.u64=n;
    c.r12.u64=c.lr=0x8274c2f0;
    c.r26.u64=0;c.r28.u64=n;c.r29.u64=src+n*8;c.ctr.u64=0;
    c.cr0.compare<int32_t>(0,0,c.xer);
    c.cr6.compare<int32_t>(n,n,c.xer);
}
static void check(U n,U m,unsigned mode){
    auto c=setup(n,m,mode);
    PPCContext expected;
    std::memcpy(&expected,&c,sizeof c);
    reference(expected);
    std::vector<B> memory(at(obj,span),at(obj,span)+span);
    setup(n,m,mode);
    assert(nx2_resize_grow(c,arena.Base()));
    assert(!std::memcmp(&expected,&c,sizeof c));
    assert(!std::memcmp(memory.data(),at(obj,span),span));
    assert(get<uint16_t>(obj+8)==n && get<uint16_t>(obj+10)==n+1);
    assert(get<uint16_t>(child+10)==n+1);
}
static void fallback(PPCContext c){
    PPCContext before;
    std::memcpy(&before,&c,sizeof c);
    std::vector<B> memory(at(obj,span),at(obj,span)+span);
    assert(!nx2_resize_grow(c,arena.Base()));
    assert(!std::memcmp(memory.data(),at(obj,span),span));
    assert(!std::memcmp(&before,&c,sizeof c));
}
int main(){
    assert(arena.Reserve() && arena.Commit(obj,span));
    for(unsigned mode=0;mode<4;++mode){
        check(16,17,mode);check(257,511,mode);check(2010,2011,mode);
        check(32766,32767,mode);
    }
    std::puts("PASS growth, plain nodes, repeated references, self references, registers and stack");
    fallback(setup(0,17,0));fallback(setup(15,16,0));
    fallback(setup(16,16,1));fallback(setup(20,17,2));
    fallback(setup(16,32768,0));
    for(U ref:{0u,1u,0x60000000u,src,dst,sp,obj+4}){
        auto c=setup(16,17,1);put(src+15*8,ref);fallback(c);
    }
    for(U refs:{0u,65520u}){
        auto c=setup(16,17,1);put<uint16_t>(child+10,refs);fallback(c);
    }
    for(U buffer:{0u,1u,src+8,obj,sp-8,0x60000000u,0xfffffffcu}){
        auto c=setup(16,17,0);c.r3.u64=buffer;put(obj,buffer);fallback(c);
    }
    auto c=setup(16,17,0);put(obj,dst+8);fallback(c);
    c=setup(16,17,0);put<uint16_t>(obj+8,15);fallback(c);
    c=setup(16,17,0);c.r25.u64=0x60000000;fallback(c);
    c=setup(16,17,0);c.r1.u64=0;fallback(c);
    // The image mirror maps these two different addresses onto one page.
    assert(arena.Commit(0x80010000,4096));
    assert(at(0x80010000)==at(0x90010000));
    c=setup(16,17,0);c.r25.u64=0x80010000;c.r3.u64=0x90010000;put(obj,c.r3.u32);
    fallback(c);
    std::puts("PASS original-loop fallback for shrink, invalid counts, aliasing and unmapped memory");
}
