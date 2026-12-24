// SPDX-License-Identifier: GPL-2.0-only
// Standalone host test. Compile this file with heap.cpp and ../guestmem/arena.cpp
// against the public ReXGlue SDK include directory and C++23 threading support.
#include "heap.h"
#include "../guestmem/arena.h"
#include <rex/ppc/context.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <thread>

REX_EXTERN(rexcrt_RtlAllocateHeap);
REX_EXTERN(rexcrt_RtlReAllocateHeap);
REX_EXTERN(rexcrt_RtlFreeHeap);
REX_EXTERN(rexcrt_RtlSizeHeap);

using namespace band3::nx2;
namespace {
using U=uint32_t;
constexpr U kFirst=band3::nx2::kTitleHeapBase,kCapacity=band3::nx2::kTitleHeapBytes,kEnd=kFirst+kCapacity;
struct Caller {
    uint8_t* base;
    U owner;
    PPCContext ctx{};
    U call(PPCFunc* f,U value,U flags=0,U size=0){
        ctx.r3.u64=owner;
        ctx.r4.u64=flags;
        ctx.r5.u64=value;
        ctx.r6.u64=size;
        f(ctx,base);
        return ctx.r3.u32;
    }
    U alloc(U size,U flags=0){return call(rexcrt_RtlAllocateHeap,size,flags);}
    U free(U addr){return call(rexcrt_RtlFreeHeap,addr);}
    U size(U addr){return call(rexcrt_RtlSizeHeap,addr);}
    U resize(U addr,U n,U flags=0){return call(rexcrt_RtlReAllocateHeap,addr,flags,n);}
};
void stress(uint8_t* base,U id) {
    Caller c{base,id+1};
    struct TestBlock {U address,bytes;uint8_t pattern;};
    std::array<TestBlock,64> data{};
    U state=1234567u+id;
    const auto random=[&]{state=1664525u*state+1013904223u;return state>>8;};
    const auto filled=[&](U addr,U bytes,uint8_t value){
        return std::all_of(base+addr,base+addr+bytes,[=](auto b){return b==value;});
    };
    for(int step=0;step<5000;++step) {
        TestBlock& block=data[random()%data.size()];
        auto& [addr,bytes,pattern]=block;
        if(addr){
            assert(c.size(addr)==bytes && filled(addr,bytes,pattern));
            if(random()%3==0){
                assert(c.free(addr));block={};continue;
            }
        }
        const U n=1+random()%2048;
        U next=c.resize(addr,n,8);
        assert(next>=kFirst && next<=kEnd-n && !(next%16));
        if(addr)assert(filled(next,std::min(n,bytes),pattern));
        if(n>bytes)assert(filled(next+bytes,n-bytes,0));
        pattern=uint8_t(1+random()%254);
        std::memset(base+next,pattern,n);
        addr=next;bytes=n;
    }
    for(const auto& block:data)if(block.address)assert(c.free(block.address));
}
}

int main(){
    guestmem::Arena arena;
    assert(!BindHeap(arena) && arena.Reserve());
    assert(arena.Commit(kEnd-1,1));
    assert(!BindHeap(arena));
    assert(arena.Translate(kEnd-1,1));
    assert(arena.Decommit(kEnd-4096,4096));
    assert(arena.Commit(kFirst-1,1));
    auto* base=arena.Base();
    base[kFirst-1]=0xb3;
    Caller c{base,0x1111},other{base,0x2222},wrong{base+1,0x1111};
    assert(!c.alloc(8) && !c.free(0) && c.size(kFirst)==~0u);
    assert(BindHeap(arena) && !BindHeap(arena));
    assert(arena.CommittedBytes()==4096+kCapacity);
    assert(!wrong.alloc(32) && c.free(0));
    U a=c.alloc(0), b=c.alloc(129);
    assert(a==kFirst && c.size(a)==1 && b==a+16 && c.size(b)==129);
    assert(!c.free(a+1) && !c.free(b+16) && !other.free(b) && !other.resize(a,12));
    assert(c.size(0)==~0u && other.size(b)==~0u && !c.resize(kEnd,16));
    assert(!c.alloc(~0u) && !c.resize(b,~0u) && c.size(b)==129);
    base[a]=99;
    assert(!c.resize(a,8192,16) && c.size(a)==1 && base[a]==99);
    U moved=c.resize(a,8192,8);
    assert(moved!=a && c.size(moved)==8192 && c.size(a)==~0u);
    assert(base[moved]==99 && base[moved+1]==0 && base[moved+8191]==0);
    assert(c.alloc(16,8)==a && base[a]==0 && c.free(a) && !c.free(a));
    assert(c.resize(moved,24)==moved && c.resize(moved,40,8|16)==moved);
    assert(c.resize(moved,0)==moved && c.size(moved)==1 && c.free(moved));
    assert(c.free(b));
    std::array<std::thread,4> workers;
    for(U i=0;i<workers.size();++i)workers[i]=std::thread(stress,base,i);
    for(auto& thread:workers)thread.join();
    U all=c.alloc(kCapacity);
    assert(all==kFirst && !c.alloc(1) && c.size(all)==kCapacity);
    assert(!c.resize(all,kCapacity+1) && c.free(all));
    UnbindHeap();
    assert(!arena.Translate(kFirst,1) && !arena.Translate(kEnd-1,1));
    assert(base[kFirst-1]==0xb3 && arena.CommittedBytes()==4096);
    assert(BindHeap(arena) && c.size(kFirst)==~0u);
    UnbindHeap();
    std::puts("PASS CRT heap ownership, range checks, resize, zeroing, 20,000 concurrent operations and full reuse");
}
