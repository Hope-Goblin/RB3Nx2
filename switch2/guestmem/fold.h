// SPDX-License-Identifier: GPL-2.0-only
// ReXGlue 0.10.1 map_info at a 4 KiB granularity. Keep low addresses
// and the first image view unchanged for the generated dispatch table.
#pragma once
#include <cstdint>
#include <cstddef>
#include <array>

namespace band3::nx2::guestmem {
inline constexpr std::size_t kPhysicalBase=0x90000000ull;
inline constexpr std::size_t kPhysicalBytes=0x20000000ull;
inline constexpr std::size_t kArenaBytes=0xb0010000ull;

// All alias boundaries lie on 16 MiB intervals. One indexed bias avoids a
// chain of branches at each load and store in the translated program.
inline constexpr auto kBias=[]{
    std::array<std::uint32_t,256> bias{};
    bias[0x7f]=0x11000000u;
    for(unsigned i=0x90;i<0xc0;++i)bias[i]=0xf0000000u;
    for(unsigned i=0xc0;i<0xe0;++i)bias[i]=0xd0000000u;
    for(unsigned i=0xe0;i<0x100;++i)bias[i]=0xb0001000u;
    return bias;
}();
[[gnu::always_inline]] inline constexpr std::size_t Offset(std::uint32_t addr) noexcept {
    return std::uint32_t(addr+kBias[addr>>24]);
}

inline constexpr bool ValidRange(std::uint32_t addr,std::size_t length) noexcept {
    if(!length || addr<0x10000u) return false;
    const auto end=addr<0x7f000000u?0x7f000000u:
                   addr<0x80000000u?0x80000000u:
                   addr<0x90000000u?0x90000000u:
                   addr<0xa0000000u?0xa0000000u:
                   addr<0xc0000000u?0xc0000000u:
                   addr<0xe0000000u?0xe0000000u:0xfffff000u;
    return addr<end && length<=end-addr;
}
}

#ifdef REX_CONFIG_H_INCLUDED
// This header is included immediately after the generated band3_pch.h.
// Do the address transformation before pointer arithmetic. The MMIO
// operations in the generated header must retain their handler checks.
#undef REX_RAW_ADDR
#define REX_RAW_ADDR(x) (base + ::band3::nx2::guestmem::Offset(static_cast<uint32_t>(x)))
#undef REX_LOAD_U8
#undef REX_LOAD_U16
#undef REX_LOAD_U32
#undef REX_LOAD_U64
#undef REX_LOAD_STRING
#undef REX_STORE_U8
#undef REX_STORE_U16
#undef REX_STORE_U32
#undef REX_STORE_U64
#define REX_LOAD_U8(x)  (*reinterpret_cast<volatile uint8_t*>(REX_RAW_ADDR(x)))
#define REX_LOAD_U16(x) __builtin_bswap16(*reinterpret_cast<volatile uint16_t*>(REX_RAW_ADDR(x)))
#define REX_LOAD_U32(x) __builtin_bswap32(*reinterpret_cast<volatile uint32_t*>(REX_RAW_ADDR(x)))
#define REX_LOAD_U64(x) __builtin_bswap64(*reinterpret_cast<volatile uint64_t*>(REX_RAW_ADDR(x)))
#define REX_LOAD_STRING(x,n) std::string_view(reinterpret_cast<const char*>(REX_RAW_ADDR(x)),(n))
#define REX_STORE_U8(x,y)  (*reinterpret_cast<volatile uint8_t*>(REX_RAW_ADDR(x))=(y))
#define REX_STORE_U16(x,y) (*reinterpret_cast<volatile uint16_t*>(REX_RAW_ADDR(x))=__builtin_bswap16(y))
#define REX_STORE_U32(x,y) (*reinterpret_cast<volatile uint32_t*>(REX_RAW_ADDR(x))=__builtin_bswap32(y))
#define REX_STORE_U64(x,y) (*reinterpret_cast<volatile uint64_t*>(REX_RAW_ADDR(x))=__builtin_bswap64(y))
// tools/local_registers.py proves which operands may use these. The bias
// comes from the base register alone, so repeated accesses to one object
// share it and the displacement folds into the ARM instruction.
#ifdef BAND3_NX2_CHECK_FOLD
extern "C" void nx2_fold_check(const char*,uint32_t base,int32_t displacement) noexcept;
#define NX2_FOLD_CHECK(r,d) \
  ((::band3::nx2::guestmem::Offset(uint32_t(r)+uint32_t(d))==::band3::nx2::guestmem::Offset(uint32_t(r))+int64_t(d)) \
    ?void():nx2_fold_check(__func__,uint32_t(r),d))
#else
#define NX2_FOLD_CHECK(r,d) void()
#endif
#define NX2_ADDR_D(type,r,d) (reinterpret_cast<volatile type*>(REX_RAW_ADDR(r)+int64_t(d)))
#define NX2_LOAD_D8(r,d)  (NX2_FOLD_CHECK(r,d),*NX2_ADDR_D(uint8_t,r,d))
#define NX2_LOAD_D16(r,d) (NX2_FOLD_CHECK(r,d),__builtin_bswap16(*NX2_ADDR_D(uint16_t,r,d)))
#define NX2_LOAD_D32(r,d) (NX2_FOLD_CHECK(r,d),__builtin_bswap32(*NX2_ADDR_D(uint32_t,r,d)))
#define NX2_LOAD_D64(r,d) (NX2_FOLD_CHECK(r,d),__builtin_bswap64(*NX2_ADDR_D(uint64_t,r,d)))
#define NX2_STORE_D8(r,d,y)  (NX2_FOLD_CHECK(r,d),*NX2_ADDR_D(uint8_t,r,d)=(y))
#define NX2_STORE_D16(r,d,y) (NX2_FOLD_CHECK(r,d),*NX2_ADDR_D(uint16_t,r,d)=__builtin_bswap16(y))
#define NX2_STORE_D32(r,d,y) (NX2_FOLD_CHECK(r,d),*NX2_ADDR_D(uint32_t,r,d)=__builtin_bswap32(y))
#define NX2_STORE_D64(r,d,y) (NX2_FOLD_CHECK(r,d),*NX2_ADDR_D(uint64_t,r,d)=__builtin_bswap64(y))
// The same for the guest's stack pointer. Every stack lies between 0x71000000
// and 0x7f000000, where the bias is zero (guest/boot.cpp, guest/workers.cpp).
// Only its own thread uses a stack without a call in between, so these may
// be reordered and combined.
#ifdef BAND3_NX2_CHECK_FOLD
#define NX2_STACK_CHECK(r,d) \
  ((uint32_t(r)>=0x70000000u && uint32_t(r)<0x7f000000u)?void():nx2_fold_check(__func__,uint32_t(r),d))
#else
#define NX2_STACK_CHECK(r,d) void()
#endif
#define NX2_ADDR_S(type,r,d) (reinterpret_cast<type*>(base+uint32_t(r)+int64_t(d)))
#define NX2_LOAD_S8(r,d)  (NX2_STACK_CHECK(r,d),*NX2_ADDR_S(uint8_t,r,d))
#define NX2_LOAD_S16(r,d) (NX2_STACK_CHECK(r,d),__builtin_bswap16(*NX2_ADDR_S(uint16_t,r,d)))
#define NX2_LOAD_S32(r,d) (NX2_STACK_CHECK(r,d),__builtin_bswap32(*NX2_ADDR_S(uint32_t,r,d)))
#define NX2_LOAD_S64(r,d) (NX2_STACK_CHECK(r,d),__builtin_bswap64(*NX2_ADDR_S(uint64_t,r,d)))
#define NX2_STORE_S8(r,d,y)  (NX2_STACK_CHECK(r,d),*NX2_ADDR_S(uint8_t,r,d)=(y))
#define NX2_STORE_S16(r,d,y) (NX2_STACK_CHECK(r,d),*NX2_ADDR_S(uint16_t,r,d)=__builtin_bswap16(y))
#define NX2_STORE_S32(r,d,y) (NX2_STACK_CHECK(r,d),*NX2_ADDR_S(uint32_t,r,d)=__builtin_bswap32(y))
#define NX2_STORE_S64(r,d,y) (NX2_STACK_CHECK(r,d),*NX2_ADDR_S(uint64_t,r,d)=__builtin_bswap64(y))
#undef REX_PHYS_HOST_OFFSET
#define REX_PHYS_HOST_OFFSET(x) (static_cast<int64_t>(::band3::nx2::guestmem::Offset(static_cast<uint32_t>(x)))-static_cast<int64_t>(static_cast<uint32_t>(x)))
#endif
