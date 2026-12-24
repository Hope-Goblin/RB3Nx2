// SPDX-License-Identifier: GPL-2.0-only
#include "arena.h"
#include <cstdlib>
#include <cstring>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif defined(__SWITCH2__)
#include <switch.h>
#endif

namespace band3::nx2::guestmem {
namespace {
static_assert(sizeof(std::size_t)==8);
static_assert((kArenaBytes%Arena::kAlignment)==0);
static_assert(kPhysicalBase+kPhysicalBytes+0x1000<=kArenaBytes);
constexpr std::size_t kPages=kArenaBytes/Arena::kPage;
constexpr std::size_t kMapBytes=(kPages+7)/8;

std::uint8_t* Allocate() noexcept {
#ifdef _WIN32
    // Reserve only a new OS-selected address. All later page operations must
    // stay inside this object's allocation.
    return static_cast<std::uint8_t*>(VirtualAlloc(nullptr,kArenaBytes,MEM_RESERVE,PAGE_NOACCESS));
#else
#ifdef __SWITCH2__
    // No process maps, no privileged syscalls and no fixed virtual addresses.
    // The loader may have given this NRO a heap too small for an arena.
    if(envHasHeapOverride() && envGetHeapOverrideSize()<kArenaBytes+kMapBytes) return nullptr;
#endif
    return static_cast<std::uint8_t*>(std::aligned_alloc(Arena::kAlignment,kArenaBytes));
#endif
}
void Release(std::uint8_t* memory) noexcept {
#ifdef _WIN32
    if(memory) VirtualFree(memory,0,MEM_RELEASE);
#else
    std::free(memory);
#endif
}
}

bool Arena::Reserve() noexcept {
    if(base_) return false;
    auto* map=static_cast<std::uint8_t*>(std::calloc(kMapBytes,1));
    if(!map) return false;
    auto* arena=Allocate();
    if(!arena || reinterpret_cast<uintptr_t>(arena)%kAlignment){
        Release(arena);
        std::free(map);
        return false;
    }
    pages_=map;
    base_=arena;
    return true;
}

void Arena::Reset() noexcept {
    Release(base_);
    std::free(pages_);
    pages_=nullptr;
    base_=nullptr;
    committed_=0;
}

bool Arena::Commit(std::uint32_t address,std::size_t bytes) noexcept {
    std::lock_guard lock(changing_);
    if(!base_ || !ValidRange(address,bytes))return false;
    const auto begin=Offset(address)/kPage;
    const auto end=(Offset(address)+bytes+kPage-1)/kPage;
#ifdef _WIN32
    const auto ptr=base_+begin*kPage;
    if(VirtualAlloc(ptr,(end-begin)*kPage,MEM_COMMIT,PAGE_READWRITE)!=ptr)return false;
#endif
    auto current=begin;
    while(current<end){
        if(Mapped(current)){++current;continue;}
        const auto first=current;
        do{
            pages_[current/8]|=std::uint8_t(1u<<(current%8));
            ++current;
        }while(current<end && !Mapped(current));
        const auto count=(current-first)*kPage;
#ifndef _WIN32
        // Switch 2 reserves a real heap allocation. Touch only the new pages.
        std::memset(base_+first*kPage,0,count);
#endif
        committed_+=count;
    }
    return true;
}

bool Arena::Decommit(std::uint32_t address,std::size_t bytes) noexcept {
    std::lock_guard lock(changing_);
    if(!base_ || !ValidRange(address,bytes) || address%kPage || bytes%kPage)return false;
    const auto begin=Offset(address)/kPage;
    const auto end=begin+bytes/kPage;
#ifdef _WIN32
    if(!VirtualFree(base_+begin*kPage,bytes,MEM_DECOMMIT))return false;
#endif
    for(auto p=begin;p<end;++p){
        if(!Mapped(p))continue;
        pages_[p/8]&=std::uint8_t(~(1u<<(p%8)));
        committed_-=kPage;
    }
    return true;
}

std::uint8_t* Arena::Translate(std::uint32_t address,std::size_t bytes) const noexcept {
    if(!base_ || !ValidRange(address,bytes))return nullptr;
    const auto offset=Offset(address);
    const auto end=(offset+bytes+kPage-1)/kPage;
    for(auto p=offset/kPage;p<end;){
        // Large textures and buffers cover hundreds of pages.
        if(!(p&7) && end-p>=64){
            std::uint64_t bits;
            std::memcpy(&bits,pages_+p/8,8);
            if(bits!=~std::uint64_t{})return nullptr;
            p+=64;
        }else if(!Mapped(p++))return nullptr;
    }
    return base_+offset;
}
} // namespace band3::nx2::guestmem
