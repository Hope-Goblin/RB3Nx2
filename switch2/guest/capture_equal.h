// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace band3::nx2 {
// Large, read-only snapshots normally match. Only equality is required:
// four independent vectors accumulate every changed bit, with no ordered
// first-difference search and one horizontal test per 2 KiB. The guest may
// still replace any byte, even on adjacent draws within the same frame.
inline bool CaptureBytesEqual(const void* a, const void* b, std::size_t bytes) noexcept {
    if (!bytes || a == b) return true;
    auto* p = static_cast<const std::uint8_t*>(a);
    auto* q = static_cast<const std::uint8_t*>(b);
#if (defined(__aarch64__) && defined(__ARM_NEON)) || (defined(__SSE2__) && defined(__GNUC__))
    using Vec = std::uint8_t __attribute__((vector_size(16)));
    auto diff = [](const std::uint8_t* p, const std::uint8_t* q) {
        Vec x, y;
        std::memcpy(&x, p, sizeof(x));
        std::memcpy(&y, q, sizeof(y));
        return x ^ y;
    };
    if (bytes >= 256) {
        // Fast rejection for newly uploaded or recycled resources.
        if (std::memcmp(p, q, 16)) return false;
        do {
            Vec v0{}, v1{}, v2{}, v3{};
            const auto n = bytes >= 2048 ? std::size_t(2048) : bytes & ~std::size_t(63);
            const auto* end = p + n;
            do {
                v0 |= diff(p, q);
                v1 |= diff(p + 16, q + 16);
                v2 |= diff(p + 32, q + 32);
                v3 |= diff(p + 48, q + 48);
                p += 64;
                q += 64;
            } while (p != end);
            const Vec any = (v0 | v1) | (v2 | v3);
#if defined(__aarch64__) && defined(__ARM_NEON)
            if (vmaxvq_u8(any)) return false;
#else
            constexpr Vec zero{};
            if (std::memcmp(&any, &zero, sizeof(any))) return false;
#endif
            bytes -= n;
        } while (bytes >= 64);
    }
#endif
    return !bytes || !std::memcmp(p, q, bytes);
}
// Compare 32 blocks of 64 bytes spread over a large resource. The phase moves
// the blocks between calls. A different picture at the same address differs
// almost everywhere, so this finds a replaced resource, not a small edit.
inline bool CaptureSampleEqual(const void* a, const void* b, std::size_t bytes,
                               std::uint32_t phase) noexcept {
    constexpr std::size_t blocks = 32, width = 64;
    if (bytes < blocks * width * 2) return CaptureBytesEqual(a, b, bytes);
    auto* p = static_cast<const std::uint8_t*>(a);
    auto* q = static_cast<const std::uint8_t*>(b);
    const auto step = bytes / blocks & ~(width - 1);
    const auto shift = std::size_t(phase) * 5 * width % step;
    for (std::size_t i = 0; i < blocks; ++i) {
        const auto at = i * step + shift;
        if (std::memcmp(p + at, q + at, width)) return false;
    }
    return true;
}
} // namespace band3::nx2
