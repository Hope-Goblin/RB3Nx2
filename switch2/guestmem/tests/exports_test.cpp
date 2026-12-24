// SPDX-License-Identifier: GPL-2.0-only
#include "../exports.cpp"
#include <cassert>
#include <cstdio>
#include <thread>
#include <vector>

using namespace band3::nx2::guestmem;
int main(){
    Arena arena;
    assert(!Bind(arena));
    assert(arena.Reserve());
    // Commit launch mappings before Bind. The service must preserve these.
    constexpr U root=0x70000000,stack=0x71000000,image=0x82000000;
    assert(arena.Commit(root,0x100000));
    assert(arena.Commit(stack,0x40000));
    assert(arena.Commit(image,0x300000));
    assert(arena.Commit(0x10000,0x10000));
    assert(arena.CommitPhysical(0,0x1000000));
    auto* base=arena.Base();
    const auto startup=arena.CommittedBytes();
    auto call=[&](PPCFunc* fn,U a=0,U b=0,U c=0,U d=0,U e=0,U f=0){
        PPCContext ctx{};
        ctx.r3.u64=a;ctx.r4.u64=b;ctx.r5.u64=c;ctx.r6.u64=d;ctx.r7.u64=e;ctx.r8.u64=f;
        fn(ctx,base);return ctx.r3.u32;
    };
    auto* p=arena.Translate(root,512);
    auto alloc=[&](U at,U n,U type,U flags=4){
        write32(p,at);write32(p+4,n);
        return call(__imp__NtAllocateVirtualMemory,root,root+4,type,flags);
    };
    auto freeVMCall=[&](U at,U n,U type){
        write32(p,at);write32(p+4,n);
        return call(__imp__NtFreeVirtualMemory,root,root+4,type);
    };
    auto query=[&](U at,U index){
        assert(call(__imp__NtQueryVirtualMemory,at,root+64,0)==0);
        return read32(p+64+4*index);
    };
    assert(alloc(0,page,commit)==invalid);
    assert(Bind(arena) && !Bind(arena));
    assert(call(__imp__NtAllocateVirtualMemory,0xfffffff0,root+4,commit,4)==invalid);
    assert(alloc(0,0,reserve)==invalid);
    for(U fixed:{root,stack,image,0x40010000u,0xa0000000u,0x7f000000u,0x10000u}){
        assert(alloc(fixed,0x1000,reserve|commit)!=0);
        assert(freeVMCall(fixed,0,release)!=0);
    }
    assert(query(image,4)==commit);
    assert(alloc(0,0x14321,reserve)==0);
    U a=read32(p);
    assert(a==0x20000 && read32(p+4)==0x20000);
    assert(!arena.Translate(a,1) && query(a,4)==reserve);
    assert(alloc(a+1,0x1000,commit)==0 && read32(p+4)==0x2000);
    assert(query(a,4)==commit && query(a,3)==0x2000 && query(a+0x2000,4)==reserve);
    assert(call(__imp__MmQueryAddressProtect,a)==4);
    auto* bytes=arena.Translate(a,8192);
    assert(bytes && bytes[0]==0);bytes[0]=123;
    assert(!alloc(a,0x1000,commit) && bytes[0]==123);
    assert(alloc(a+0x1000,0x30000,commit)!=0);
    assert(freeVMCall(a,4096,decommit)==0 && !arena.Translate(a,1));
    assert(freeVMCall(a,0,release)==0 && query(a,4)==0x10000);
    assert(alloc(0,1,commit|large|reserve)==0);
    U high=read32(p);
    assert(high==0x60000000 && read32(p+4)==0x10000);
    assert(alloc(0,page,commit|reserve|large|topDown)==0 && read32(p)==0x6fff0000);

    std::array<U,3> keys{};
    int i=0;
    for(U mode:{0u,large,huge}){
        U ptr=call(__imp__MmAllocatePhysicalMemoryEx,0,0x4321,mode|4,0x2000000,0x18000000,0x10000);
        assert(ptr);
        U raw=call(__imp__MmGetPhysicalAddress,ptr);
        assert(raw>=0x2000000 && raw<0x18000000 && raw%0x10000==0);
        assert(arena.Translate(ptr,0x4321)==arena.TranslatePhysical(raw,0x4321));
        const auto size=call(__imp__MmQueryAllocationSize,ptr);
        assert(size==(mode==huge?unit:mode==large?big:0x5000u));
        assert(call(__imp__MmQueryAddressProtect,ptr)==4);
        assert(query(ptr,4)==commit);
        keys[i++]=ptr;
    }
    assert(!call(__imp__MmAllocatePhysicalMemoryEx,0,0xfffffff0,4,0,0xffffffff,0));
    assert(!call(__imp__MmAllocatePhysicalMemoryEx,0,4096,4,0,0xff,0));
    assert(!call(__imp__MmAllocatePhysicalMemoryEx,0,4096,0,0,0xffffffff,0));
    for(U addr:keys){
        call(__imp__MmFreePhysicalMemory,0,addr);
        assert(!arena.Translate(addr,1));
    }
    // The page map must pick exactly the block that the region walk picks,
    // in every state of a fragmented heap.
    {
        std::vector<U> live;
        U seed=12345;
        auto random=[&](U n){seed=seed*1664525u+1013904223u;return (seed>>8)%n;};
        for(int step=0;step<20000;++step){
            const U size=1+random(random(8)?0x9000:0x200000),align=random(4)?0:page<<random(8);
            const U lo=random(3)?0:random(0x10000000),hi=random(3)?0xffffffffu:0x10000000+random(0x10000000);
            const U first=phys+Max(lo,unit),last=phys+Min(hi,physicalLimit-1)+1;
            const U want=gap(first,last,up(size,page),up(Max(align,page),page),true);
            assert(want==physicalGap(first,last,up(size,page),up(Max(align,page),page)));
            const U got=call(__imp__MmAllocatePhysicalMemoryEx,0,size,4,lo,hi,align);
            assert(want?got && canonical(got)==want:!got);
            if(got)live.push_back(got);
            while(live.size()>1500 || (!live.empty() && !random(3))){
                const U i=random(U(live.size()));
                call(__imp__MmFreePhysicalMemory,0,live[i]);
                live[i]=live.back();live.pop_back();
            }
        }
        for(U at:live)call(__imp__MmFreePhysicalMemory,0,at);
    }
    U x=call(__imp__ExAllocatePoolTypeWithTag,0x28,0x11223344,1);
    assert(x && (x%page)==8 && base[x-6]==0xaa && read32(base+x-4)==0x11223344);
    U y=call(__imp__ExAllocatePoolWithTag,0x1001,0,1);
    assert(y && y%page==0);
    assert(call(__imp__MmQueryStatistics,root+128)==small);
    write32(p+128,104);
    assert(!call(__imp__MmQueryStatistics,root+128));
    assert(read32(p+132)==0x20000 && read32(p+128+28)==3);
    call(__imp__ExFreePool,x);call(__imp__ExFreePool,y);
    assert(!arena.Translate(x,1) && !arena.Translate(y,1));
    std::vector<std::thread> workers;
    for(int j=0;j<4;++j)workers.emplace_back([&]{
        for(int k=0;k<100;++k){
            auto addr=call(__imp__ExAllocatePoolWithTag,32,0x1234,0);
            assert(addr && read32(base+addr-4)==0x1234);
            call(__imp__ExFreePool,addr);
        }
    });
    for(auto& t:workers)t.join();
    Unbind();
    assert(arena.CommittedBytes()==startup);
    assert(arena.Translate(root,1) && arena.Translate(stack,1));
    assert(!arena.Translate(high,1));
    std::puts("PASS 12 guest memory imports, startup isolation, reserve/commit, query, physical aliases, tags and 400 concurrent pool cycles");
}
