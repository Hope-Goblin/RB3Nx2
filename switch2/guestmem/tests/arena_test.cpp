// SPDX-License-Identifier: GPL-2.0-only
#include <cassert>
#include <cstdio>
#include <string_view>
#include <limits>
#include <array>
#include <cstring>
// Opt in to the same memory access overrides as the generated ARM64 code.
#define REX_CONFIG_H_INCLUDED
#include "../arena.h"

using namespace band3::nx2::guestmem;
int main(){
    static_assert(Offset(0x7f000000)==Offset(0xc0000000));
    static_assert(Offset(0x92800000)==Offset(0x82800000));
    static_assert(Offset(0xe0000000)==Offset(0xc0001000));
    static_assert(!ValidRange(0,1) && !ValidRange(0x10000,0));
    static_assert(!ValidRange(0xffffffffu,1));
    static_assert(!ValidRange(0x10020u,SIZE_MAX));
    static_assert(!ValidRange(0x7effffffu,2));
    static_assert(!ValidRange(0x7fffffffu,2));
    static_assert(!ValidRange(0x8fffffffu,2));
    static_assert(!ValidRange(0x9fffffffu,2));
    static_assert(!ValidRange(0xbfffffffu,2));
    static_assert(!ValidRange(0xdfffffffu,2));
    static_assert(!ValidRange(0xffffefffu,2));
    Arena arena;
    assert(!arena.Base());
    assert(!arena.Commit(0x10000,1));
    assert(!arena.Decommit(0x10000,4096));
    assert(!arena.Translate(0x10000,1));
    if(!arena.Reserve()){std::puts("Guest arena unavailable");return 1;}
    assert(!arena.Reserve());
    auto* base=arena.Base();
    assert(base && !(reinterpret_cast<uintptr_t>(base)%65536));
    assert(arena.CommittedBytes()==0);
    assert(!arena.Commit(0x800,4));
    assert(!arena.Commit(0xfff0,0x10000));
    assert(!arena.Commit(0x7f000000,SIZE_MAX));
    assert(!arena.CommitPhysical(0xffffffff,2));
    assert(!arena.TranslatePhysical(0xff00,8));
    assert(!arena.Translate(0x82000000,8));
    // A 0xEF0000-byte image with 2,618,372 64-bit dispatch entries follows.
    constexpr size_t image=0xef0000, slots=2618372;
    constexpr uint32_t start=0x82000000, table=start+image;
    constexpr size_t extent=image+8*slots;
    assert(arena.Commit(start,extent));
    assert(arena.CommittedBytes()==((extent+4095)&~size_t(4095)));
    assert(arena.Translate(start,extent)==base+start);
    assert(arena.Translate(start+0x10000000,extent)==base+start);
    assert(arena.Translate(table,8*slots)==base+table);
    REX_STORE_U32(start,0x34567890);
    assert(REX_LOAD_U8(start)==0x34 && REX_LOAD_U16(start+2)==0x7890);
    assert(REX_LOAD_U32(0x92000000)==0x34567890);
    REX_STORE_U64(table+8*(slots-1),0xffedcba987654321ull);
    assert(REX_LOAD_U64(table+0x10000000+8*(slots-1))==0xffedcba987654321ull);
    assert(arena.Decommit(start,(extent+4095)&~size_t(4095)));
    assert(arena.CommittedBytes()==0);
    assert(!arena.Translate(start,1));
    assert(!arena.Translate(0x92000000,1));

    // Physical 4 KiB bias, GPU writeback, and full 512 MiB addressing.
    assert(arena.CommitPhysical(0x1000,1));
    assert(arena.CommittedBytes()==4096);
    auto raw=arena.TranslatePhysical(0x1000,8);
    assert(raw==base+0x90001000);
    for(uint32_t addr:{0x7f001000u,0xa0001000u,0xc0001000u,0xe0000000u}){
        assert(arena.Translate(addr,8)==raw);
        assert(!arena.Translate(addr,4097));
        assert(REX_RAW_ADDR(addr)==raw);
    }
    REX_STORE_U16(0xe0000000,0x4869);
    assert(REX_LOAD_STRING(0x7f001000,2)=="Hi");
    assert(arena.Commit(0xc0000000,3*4096));
    assert(arena.CommittedBytes()==3*4096);
    assert(REX_LOAD_U16(0xa0001000)==0x4869);
    assert(!arena.Decommit(0xc0000001,4096));
    assert(!arena.Decommit(0xc0000000,2048));
    assert(arena.Decommit(0xe0000000,4096));
    assert(!arena.Translate(0x7f001000,1) && !arena.Translate(0xc0000000,4097));
    assert(arena.TranslatePhysical(0x2000,16));
    assert(arena.Commit(0x7f001000,4096));
    assert(REX_LOAD_U16(0xa0001000)==0);
    assert(arena.Commit(0xffffefff,1));
    REX_STORE_U8(0xffffefff,0xab);
    assert(REX_LOAD_U8(0xdfffffff)==0xab);
    assert(*arena.TranslatePhysical(0x1fffffff,1)==0xab);
    assert(!arena.Translate(0xfffff000,1));
    assert(arena.Commit(0x10000,4096));
    REX_STORE_U8(0x10001,0x99);
    assert(*arena.Translate(0x10001,1)==0x99);
    arena.Reset(); arena.Reset();
    assert(!arena.Base() && !arena.CommittedBytes());
    assert(arena.Reserve() && arena.Commit(0x10000,1));
    assert(!*arena.Translate(0x10001,1));
    std::puts("PASS Full arena, image and dispatch layout, virtual and physical aliases, page state and byte order");
}
