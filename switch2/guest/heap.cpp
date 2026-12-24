// SPDX-License-Identifier: GPL-2.0-only
// Switch 2 implementation of the ReXGlue 0.10.1 rexcrt_Rtl*Heap PPC ABI.
// All metadata lives outside the guest arena. Guest writes cannot corrupt
// the free list or cause a size header to be treated as a host pointer.
#include "heap.h"
#include "../guestmem/arena.h"
#include <rex/ppc/context.h>
#include <array>
#include <bit>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <new>

namespace band3::nx2 {
namespace {
using U=std::uint32_t;
using Arena=guestmem::Arena;
constexpr U kFirst=kTitleHeapBase,kCapacity=kTitleHeapBytes,kEnd=kTitleHeapEnd;
constexpr U kAlignment=16, kZero=8, kInPlace=16, kBadSize=~U(0);
constexpr U bin(U n) { return std::bit_width(n/kAlignment)-1; }
constexpr U aligned(U n){return (n+kAlignment-1)&~(kAlignment-1);}

struct Block {
    U start,capacity;
    U requested=0,owner=0; // requested == 0 denotes a free block
    Block* prev=nullptr;
    Block* next=nullptr;
};

struct Heap {
    // Map nodes have stable addresses. Free lists group similar sizes while
    // map order gives both physical neighbours for coalescing and resizing.
    std::map<U,Block> blocks;
    std::array<Block*,bin(kCapacity)+1> heads{};
    Arena* arena=nullptr;
    std::uint8_t* base=nullptr;

    void link(Block& b) {
        auto& head=heads[bin(b.capacity)];
        b.requested=b.owner=0;
        b.prev=nullptr;
        b.next=head;
        if(head)head->prev=&b;
        head=&b;
    }
    void unlink(Block& b) {
        if(b.prev)b.prev->next=b.next;
        else heads[bin(b.capacity)]=b.next;
        if(b.next)b.next->prev=b.prev;
        b.prev=b.next=nullptr;
    }
    Block* find(U capacity) {
        for(U i=bin(capacity);i<heads.size();++i)
            for(Block* p=heads[i];p;p=p->next)
                if(p->capacity>=capacity)return p;
        return nullptr;
    }
    using Iter=std::map<U,Block>::iterator;
    Iter owned(U owner,U addr){
        if(addr<kFirst || addr>=kEnd || addr%kAlignment)return blocks.end();
        auto it=blocks.find(addr);
        if(it==blocks.end() || !it->second.requested || it->second.owner!=owner)
            return blocks.end();
        return it;
    }
    void release(Iter it) {
        auto right=std::next(it);
        if(right!=blocks.end() && !right->second.requested){
            unlink(right->second);
            it->second.capacity+=right->second.capacity;
            blocks.erase(right);
        }
        if(it!=blocks.begin()){
            auto left=std::prev(it);
            if(!left->second.requested){
                unlink(left->second);
                left->second.capacity+=it->second.capacity;
                blocks.erase(it);
                it=left;
            }
        }
        link(it->second);
    }
    U allocate(U owner,U flags,U size){
        if(!size)size=1;
        if(size>kCapacity)return 0;
        const U need=aligned(size);
        auto* block=find(need);
        if(!block)return 0;
        if(block->capacity>need){
            // Insert before changing any live state, guaranteeing an undisturbed
            // free list even when the host allocator is short of memory.
            const U start=block->start+need;
            auto tail=blocks.emplace(start,Block{start,block->capacity-need});
            if(!tail.second)return 0;
            unlink(*block);
            block->capacity=need;
            link(tail.first->second);
        }else unlink(*block);
        block->owner=owner;
        block->requested=size;
        if(flags&kZero)std::memset(base+block->start,0,size);
        return block->start;
    }
    U resize(U owner,U flags,U addr,U size) {
        if(!addr)return allocate(owner,flags,size);
        if(!size)size=1;
        if(size>kCapacity)return 0;
        auto it=owned(owner,addr);
        if(it==blocks.end())return 0;
        auto& block=it->second;
        const U need=aligned(size);
        if(need<block.capacity){
            U start=addr+need;
            auto tail=blocks.emplace(start,Block{start,block.capacity-need});
            if(!tail.second)return 0;
            block.capacity=need;
            release(tail.first);
        }else if(need>block.capacity){
            const U extra=need-block.capacity;
            auto right=std::next(it);
            if(right!=blocks.end() && !right->second.requested && right->second.capacity>=extra){
                unlink(right->second);
                if(right->second.capacity==extra)blocks.erase(right);
                else {
                    // Reuse the existing free metadata node without allocation.
                    auto node=blocks.extract(right);
                    node.key()+=extra;
                    node.mapped().start+=extra;
                    node.mapped().capacity-=extra;
                    link(blocks.insert(std::move(node)).position->second);
                }
                block.capacity=need;
            }else {
                if(flags&kInPlace)return 0;
                U dest=allocate(owner,0,size);
                if(!dest)return 0;
                std::memcpy(base+dest,base+addr,block.requested);
                if(flags&kZero)std::memset(base+dest+block.requested,0,size-block.requested);
                release(it);
                return dest;
            }
        }
        if((flags&kZero) && size>block.requested)
            std::memset(base+addr+block.requested,0,size-block.requested);
        block.requested=size;
        return addr;
    }
} heap;
static_assert(guestmem::Offset(kFirst)==kFirst && guestmem::Offset(kEnd-1)==kEnd-1);
std::mutex guard;

enum class Op {Alloc,Free,Size,Resize};
U invoke(Op op,PPCContext& ctx,std::uint8_t* base) {
    std::lock_guard lock(guard);
    const U owner=ctx.r3.u32,flags=ctx.r4.u32,arg=ctx.r5.u32;
    if(!heap.arena || base!=heap.base || heap.arena->Base()!=base)
        return op==Op::Size?kBadSize:0;
    try{
        if(op==Op::Alloc)return heap.allocate(owner,flags,arg);
        if(op==Op::Resize)return heap.resize(owner,flags,arg,ctx.r6.u32);
        if(op==Op::Free && !arg)return 1;
        auto it=heap.owned(owner,arg);
        if(op==Op::Size)return it==heap.blocks.end()?kBadSize:it->second.requested;
        if(it==heap.blocks.end())return 0;
        heap.release(it);
        return 1;
    }catch(const std::bad_alloc&){return 0;}
}
}

bool BindHeap(guestmem::Arena& arena){
    std::lock_guard lock(guard);
    if(heap.arena || !arena.Base())return false;
    for(U p=kFirst;p<kEnd;p+=Arena::kPage)
        if(arena.Translate(p,1))return false;
    try{heap.blocks.emplace(kFirst,Block{kFirst,kCapacity});}
    catch(const std::bad_alloc&){return false;}
    if(!arena.Commit(kFirst,kCapacity)){heap.blocks.clear();return false;}
    heap.base=arena.Base();
    heap.arena=&arena;
    heap.link(heap.blocks.begin()->second);
    return true;
}

void UnbindHeap(){
    std::lock_guard lock(guard);
    if(!heap.arena)return;
    if(heap.arena->Base()==heap.base)heap.arena->Decommit(kFirst,kCapacity);
    heap.arena=nullptr;
    heap.base=nullptr;
    heap.heads.fill(nullptr);
    heap.blocks.clear();
}

extern "C" REX_FUNC(rexcrt_RtlAllocateHeap){ctx.r3.u64=invoke(Op::Alloc,ctx,base);}
extern "C" REX_FUNC(rexcrt_RtlReAllocateHeap){ctx.r3.u64=invoke(Op::Resize,ctx,base);}
extern "C" REX_FUNC(rexcrt_RtlFreeHeap){ctx.r3.u64=invoke(Op::Free,ctx,base);}
extern "C" REX_FUNC(rexcrt_RtlSizeHeap){ctx.r3.u64=invoke(Op::Size,ctx,base);}
}
