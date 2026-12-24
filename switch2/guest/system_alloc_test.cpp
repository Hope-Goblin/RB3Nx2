// SPDX-License-Identifier: GPL-2.0-only
// Host test: compile as C++23 with system_alloc.cpp, heap.cpp, ../guestmem/arena.cpp
// and the complete pinned SDK include directory. Keep assertions enabled.
#include "system_alloc.h"
#include "heap.h"
#include "../guestmem/arena.h"
#include <rex/ppc/context.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>

REX_EXTERN(__imp__XamAlloc);
REX_EXTERN(__imp__XamFree);
REX_EXTERN(__imp__RtlUnicodeStringToAnsiString);
REX_EXTERN(__imp__RtlFreeAnsiString);
REX_EXTERN(__imp__RtlUpcaseUnicodeChar);
REX_EXTERN(rexcrt_RtlAllocateHeap);
REX_EXTERN(rexcrt_RtlFreeHeap);

using namespace band3::nx2;
using U = std::uint32_t;
using Byte = std::uint8_t;

namespace {
U call(Byte* base, PPCFunc* fn, U a, U b = 0, U c = 0) {
    PPCContext ctx{};
    ctx.r3.u64 = a;
    ctx.r4.u64 = b;
    ctx.r5.u64 = c;
    ctx.r6.u64 = 0xaabbccdd11223344ull;
    fn(ctx, base);
    assert(ctx.r6.u64 == 0xaabbccdd11223344ull);
    return ctx.r3.u32;
}
void put16(Byte* p, U n) {
    p[0] = n >> 8;
    p[1] = n;
}
U get32(const Byte* p) {
    return (U{p[0]} << 24) | (U{p[1]} << 16) | (U{p[2]} << 8) | p[3];
}
void descriptor(Byte* p, U n, U cap, U at) {
    put16(p, n);
    put16(p + 2, cap);
    put16(p + 4, at >> 16);
    put16(p + 6, at);
}
}

int main() {
    guestmem::Arena arena;
    assert(!BindSystemAlloc(arena));
    assert(arena.Reserve() && arena.Commit(0x10000, 0x20000));
    assert(arena.Commit(0xa0040000, 4096));
    assert(!BindSystemAlloc(arena) && BindHeap(arena));
    assert(BindSystemAlloc(arena) && !BindSystemAlloc(arena));
    Byte* base = arena.Base();
    constexpr U out = 0x10005, dest = 0x10013, source = 0x10023, buf = 0x10041;
    constexpr U badDest = 0xc00000ef, badSource = 0xc00000f0, overflow = 0x80000005;
    auto xam = [&](U n) {
        assert(call(base, __imp__XamAlloc, 0, n, out) == 0);
        return get32(base + out);
    };
    auto release = [&](U p) { return call(base, __imp__XamFree, p); };
    auto convert = [&](U flag) {
        return call(base, __imp__RtlUnicodeStringToAnsiString, dest, source, flag);
    };
    auto clear = [&] {
        call(base, __imp__RtlFreeAnsiString, dest);
        assert(!get32(base + dest) && !get32(base + dest + 4));
    };
    assert(call(base, __imp__XamAlloc, 1, 8, out) == 87);
    assert(call(base + 1, __imp__XamAlloc, 0, 8, out) == 87);
    assert(call(base, __imp__XamAlloc, 0, 8, 0x2fffd) == 87);
    assert(call(base, __imp__XamAlloc, 0, 8, 0xfffffffe) == 87);
    assert(!release(0) && !xam(UINT32_MAX) && !xam(band3::nx2::kTitleHeapBytes+1));
    U a = xam(3), b = xam(129);
    assert(a && b && a != b && !(a % 32) && !(b % 32));
    assert(arena.Translate(b, 129));
    std::memset(base + b, 77, 129);
    assert(release(b + 1) == 87 && !release(b) && release(b) == 87);
    b = xam(129);
    assert(b && std::all_of(base + b, base + b + 129, [](Byte c) { return !c; }));
    descriptor(base + dest, 0, 3, a);
    clear(); // Foreign allocation must not be freed by RtlFreeAnsiString.
    assert(!release(a) && !release(b));

    // Unaligned descriptors, folded alias, embedded NUL and surrogate pair.
    constexpr U alias = 0xc0040001;
    auto* input = arena.Translate(0xa0040001, 10);
    assert(input && input == arena.Translate(alias, 10));
    U i = 0;
    for (U unit : {0x41, 0x00, 0xe9, 0xd83c, 0xdfb8}) {
        put16(input + i, unit);
        i += 2;
    }
    descriptor(base + source, 10, 10, alias);
    descriptor(base + dest, 0, 0, 0);
    assert(!convert(1));
    const Byte expected[]{0x41, 0, 0xc3, 0xa9, 0xf0, 0x9f, 0x8e, 0xb8, 0};
    const U addr = get32(base + dest + 4);
    assert(get32(base + dest) == 0x00080009 && addr && !(addr % 32));
    assert(!std::memcmp(base + addr, expected, sizeof expected));
    assert(release(addr) == 87);
    clear();
    clear();

    for (U cap = 0; cap < 12; ++cap) {
        std::memset(base + buf - 1, 0xaa, 15);
        descriptor(base + dest, 0, cap, buf);
        assert(convert(0) == (cap < sizeof expected ? overflow : 0));
        assert(get32(base + dest) == cap && get32(base + dest + 4) == buf);
        assert(base[buf - 1] == 0xaa && base[buf + cap] == 0xaa);
        if (cap) {
            assert(!base[buf + cap - 1]);
            assert(!std::memcmp(base + buf, expected, std::min<U>(cap - 1, sizeof expected)));
        }
    }
    descriptor(base + dest, 0, 12, 0x2fffe);
    assert(convert(0) == badDest);
    assert(call(base, __imp__RtlUnicodeStringToAnsiString, 0, source, 1) == badDest);
    assert(call(base, __imp__RtlUnicodeStringToAnsiString, dest, 0, 1) == badSource);
    descriptor(base + source, 4, 2, alias);
    assert(convert(1) == badSource);
    descriptor(base + source, 3, 4, alias);
    assert(convert(1) == badSource);
    descriptor(base + source, 2, 2, 0x2ffff);
    assert(convert(1) == badSource);
    descriptor(base + source, 2, 2, alias + 6);
    assert(convert(1) == badSource); // missing low surrogate
    descriptor(base + source, 2, 2, alias + 8);
    assert(convert(1) == badSource); // unpaired low surrogate
    descriptor(base + source, 65534, 65534, 0x20000);
    std::memset(base + 0x20000, 0x30, 65534);
    assert(convert(1) == badSource); // UTF-8 byte count won't fit
    descriptor(base + source, 0, 0, 0);
    assert(!convert(1) && get32(base + dest) == 1 && !base[get32(base + dest + 4)]);
    clear();

    auto up = [&](U n) { return call(base, __imp__RtlUpcaseUnicodeChar, n); };
    assert(up('a') == 'A' && up(0xe9) == 0xc9 && up(0xdf) == 0xdf);
    assert(up(0x3c2) == 0x3a3 && up(0x44f) == 0x42f && up(0x1f80) == 0x1f88);
    assert(up(0xff41) == 0xff21 && up(0xd834) == 0xd834 && up(0xffff0062) == 'B');
    U changed = 0;
    for (U n = 0; n <= 65535; ++n) {
        const U mapped = up(n);
        assert(mapped <= 65535 && up(mapped) == mapped);
        changed += mapped != n;
    }
    assert(changed == 1190);

    assert(xam(4096) && !convert(1));
    UnbindSystemAlloc();
    assert(call(base, __imp__XamAlloc, 0, 8, out) == 87);
    assert(convert(1) == badDest);
    assert(BindSystemAlloc(arena));
    U whole = call(base, rexcrt_RtlAllocateHeap, 7, 0, band3::nx2::kTitleHeapBytes);
    assert(whole && !xam(1) && convert(1) == 0xc0000017);
    assert(call(base, rexcrt_RtlFreeHeap, 7, 0, whole));
    UnbindSystemAlloc();
    UnbindHeap();
    std::puts("PASS XAM heap ownership, UTF-16/UTF-8 strings, guest bounds, OOM, teardown and BMP uppercase");
}
