// SPDX-License-Identifier: GPL-2.0-only
// ABI and conversion behavior follow ReXGlue 0.10.1 xam_info.cpp,
// xboxkrnl_rtl.cpp, system/util/string_utils.h and system/xmemory.cpp.
#include "system_alloc.h"
#include "../image/xex.h"
#include "../guestmem/arena.h"
#include <rex/ppc/context.h>
#include <utf8cpp/utf8.h>
#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <map>
#include <mutex>
#include <new>
#include <string>

REX_EXTERN(rexcrt_RtlAllocateHeap);
REX_EXTERN(rexcrt_RtlFreeHeap);

namespace band3::nx2 {
namespace {
using U = std::uint32_t;
using H = std::uint16_t;
using Byte = std::uint8_t;
constexpr U invalidParameter = 87, badDestination = 0xc00000ef,
            badSource = 0xc00000f0, noMemory = 0xc0000017, overflow = 0x80000005;
constexpr U alignment = 0x20;  // SystemHeapAlloc default
enum class Owner : U { Xam = 0x58414d00, Ansi = 0x414e5349 };
struct Block { U raw; Owner owner; };
std::map<U, Block> live;
std::mutex guard;
guestmem::Arena* arena{};
Byte* boundBase{};

template<class T> T load(const Byte* p) {
    T v;
    std::memcpy(&v, p, sizeof(v));
    if constexpr (std::endian::native == std::endian::little) v = std::byteswap(v);
    return v;
}
template<class T> void store(Byte* p, T v) {
    if constexpr (std::endian::native == std::endian::little) v = std::byteswap(v);
    std::memcpy(p, &v, sizeof(v));
}

bool matches(Byte* base) {
    return arena && base && base == boundBase && arena->Base() == base;
}
Byte* span(U at, U count) {
    const size_t offset=guestmem::Offset(at);
    constexpr size_t table=image::kImageBase+image::kImageSize;
    if(offset<table+(image::kCodeSize+65536)*2 && offset+count>table)return nullptr;
    return at && count ? arena->Translate(at, count) : nullptr;
}

// Use an independent PPC register frame for nested heap calls. Only this
// adapter knows the raw allocation behind each aligned guest address.
U heapCall(PPCFunc* fn, Owner owner, U flags, U value) {
    PPCContext args{};
    args.r3.u64 = static_cast<U>(owner);
    args.r4.u64 = flags;
    args.r5.u64 = value;
    fn(args, boundBase);
    return args.r3.u32;
}
bool release(Owner owner, U address) {
    if (!address) return true;
    auto it = live.find(address);
    if (it == live.end() || it->second.owner != owner) return false;
    if (!heapCall(rexcrt_RtlFreeHeap, owner, 0, it->second.raw)) return false;
    live.erase(it);
    return true;
}
U allocate(Owner owner, U count) {
    const U size = std::max(count, U{1});
    if (size > UINT32_MAX - (alignment - 1)) return 0;
    const U raw = heapCall(rexcrt_RtlAllocateHeap, owner, 8, size + alignment - 1);
    if (!raw) return 0;
    const U address = (raw + alignment - 1) & ~(alignment - 1);
    try {
        if (address >= raw && span(address, size) &&
            live.emplace(address, Block{raw, owner}).second) return address;
    } catch (const std::bad_alloc&) {
        // Return the guest allocation as well if host bookkeeping failed.
    }
    heapCall(rexcrt_RtlFreeHeap, owner, 0, raw);
    return 0;
}

// Both descriptors use 16-bit byte counts and a 32-bit guest address.
// Snapshot the counted source before writing a possibly overlapping target.
U convert(U destAddress, U sourceAddress, bool create) {
    Byte* dest = span(destAddress, 8);
    if (!dest) return badDestination;
    const Byte* source = span(sourceAddress, 8);
    if (!source) return badSource;
    const U bytes = load<H>(source);
    if ((bytes & 1) || bytes > load<H>(source + 2)) return badSource;
    const Byte* data = span(load<U>(source + 4), bytes);
    if (bytes && !data) return badSource;

    std::u16string units(bytes / 2, u'\0');
    for (U i = 0; i < bytes; i += 2) units[i / 2] = load<H>(data + i);
    std::string text;
    utf8::utf16to8(units.begin(), units.end(), std::back_inserter(text));
    if (text.size() > UINT16_MAX - 1) return badSource;
    const U length = static_cast<U>(text.size());
    if (create) {
        const U address = allocate(Owner::Ansi, length + 1);
        if (!address) return noMemory;
        // allocate verified the full span, including room for the terminator.
        auto* target = span(address, length + 1);
        if (!target) {
            release(Owner::Ansi, address);
            return noMemory;
        }
        std::memcpy(target, text.c_str(), length + 1);
        store<H>(dest, length);
        store<H>(dest + 2, length + 1);
        store<U>(dest + 4, address);
        return 0;
    }

    // ReXGlue 0.10.1 leaves the caller-owned descriptor unchanged. Always
    // terminate the final byte when there is space, even on truncation.
    const U capacity = load<H>(dest + 2);
    if (!capacity) return overflow;
    Byte* target = span(load<U>(dest + 4), capacity);
    if (!target) return badDestination;
    std::memcpy(target, text.c_str(), std::min(length + 1, capacity - 1));
    target[capacity - 1] = 0;
    return capacity <= length ? overflow : 0;
}

struct UpperRange { H first, last, mappedFirst, stride; };
constexpr UpperRange upper[] = {
#include "system_alloc_upper.inc"
};
H uppercase(H unit) {
    const auto it = std::lower_bound(std::begin(upper), std::end(upper), unit,
        [](const UpperRange& range, H key) { return range.last < key; });
    if (it == std::end(upper) || unit < it->first || (unit - it->first) % it->stride)
        return unit;
    return static_cast<H>(it->mappedFirst + (unit - it->first));
}
}  // namespace

bool BindSystemAlloc(guestmem::Arena& memory) {
    std::lock_guard lock(guard);
    if (arena || !memory.Base()) return false;
    arena = &memory;
    boundBase = memory.Base();
    // Confirm the bound CRT heap belongs to this arena before accepting calls.
    const U probe = allocate(Owner::Xam, 1);
    if (probe && release(Owner::Xam, probe)) return true;
    live.clear();
    arena = nullptr;
    boundBase = nullptr;
    return false;
}
void UnbindSystemAlloc() {
    std::lock_guard lock(guard);
    if (matches(boundBase)) {
        for (auto [address, block] : live)
            heapCall(rexcrt_RtlFreeHeap, block.owner, 0, block.raw);
    }
    live.clear();
    arena = nullptr;
    boundBase = nullptr;
}

REX_EXTERN(__imp__XamAlloc) {
    std::lock_guard lock(guard);
    auto* output = matches(base) && !ctx.r3.u32 ? span(ctx.r5.u32, 4) : nullptr;
    if (!output) { ctx.r3.u64 = invalidParameter; return; }
    // As in xam_info.cpp, allocation failure is indicated by a null pointer.
    store<U>(output, allocate(Owner::Xam, ctx.r4.u32));
    ctx.r3.u64 = 0;
}
REX_EXTERN(__imp__XamFree) {
    std::lock_guard lock(guard);
    ctx.r3.u64 = matches(base) && release(Owner::Xam, ctx.r3.u32) ? 0 : invalidParameter;
}
REX_EXTERN(__imp__RtlUnicodeStringToAnsiString) {
    std::lock_guard lock(guard);
    try {
        ctx.r3.u64 = matches(base) ? convert(ctx.r3.u32, ctx.r4.u32, ctx.r5.u32 != 0)
                                   : badDestination;
    } catch (const utf8::exception&) {
        ctx.r3.u64 = badSource;
    } catch (const std::bad_alloc&) {
        ctx.r3.u64 = noMemory;
    }
}
REX_EXTERN(__imp__RtlFreeAnsiString) {
    std::lock_guard lock(guard);
    if (auto* dest = matches(base) ? span(ctx.r3.u32, 8) : nullptr) {
        release(Owner::Ansi, load<U>(dest + 4));
        std::memset(dest, 0, 8);
    }
}
REX_EXTERN(__imp__RtlUpcaseUnicodeChar) {
    // The pinned SDK leaves this export unimplemented. Map one UTF-16 code
    // unit without a host locale, multi-character expansion or surrogate loss.
    (void)base;
    ctx.r3.u64 = uppercase(static_cast<H>(ctx.r3.u32));
}
}  // namespace band3::nx2
