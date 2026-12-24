// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "src/Render/guest_formats.h"
#include <cstdint>
#include <cstring>
#if defined(__aarch64__) && defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(__SSSE3__)
#include <tmmintrin.h>
#endif

namespace band3::nx2::atlas {
namespace gf = render::guest_format;
using U = std::uint32_t;
using B = std::uint8_t;

#if (defined(__aarch64__) && defined(__ARM_NEON)) || defined(__SSSE3__)
// Four adjacent RGBA pixels share one permutation. Invalid table indices
// map to zero on both targets, and the explicit fill bits reproduce the
// Xenos constant channels. For 32-bit input fold the endian swap into the
// same lookup. Compressed blocks are byte-swapped before decompression.
struct PixelRow {
#if defined(__aarch64__) && defined(__ARM_NEON)
    uint8x16_t index, fill;
#else
    __m128i index, fill;
#endif
    PixelRow(U swizzle, U endian) {
        B selectors[16], constants[16];
        const U flip = endian ^ (endian >> 1); // 0, 1, 3, 2
        for (U i = 0; i < 16; ++i) {
            const U sel = (swizzle >> (3 * (i & 3))) & 7;
            selectors[i] = sel < 4 ? B((i & ~3u) + (sel ^ flip)) : B(255);
            constants[i] = sel > 4 ? B(255) : B(0);
        }
        std::memcpy(&index, selectors, 16);
        std::memcpy(&fill, constants, 16);
    }
    void write(const void* source, U* out) const {
        decltype(index) pixels;
        std::memcpy(&pixels, source, 16);
#if defined(__aarch64__) && defined(__ARM_NEON)
        pixels = vorrq_u8(vqtbl1q_u8(pixels, index), fill);
#else
        pixels = _mm_or_si128(_mm_shuffle_epi8(pixels, index), fill);
#endif
        std::memcpy(out, &pixels, 16);
    }
};

template<U format>
inline void decode(const B* src, const gf::FetchLayout& l, const gf::LevelPlace& p, U* out) {
    constexpr U log = format == 6 ? 2 : format == 18 ? 3 : 4;
    constexpr U step = format == 6 ? 1 : 4;
    const PixelRow row(l.swizzle, format == 6 ? l.endian : 0);
    static_assert(sizeof(gf::Rgba) == 4);
    for (U py = 0; py < l.height; py += step) {
        const U y = p.y_blocks + py / step;
        U* dest = out + py * l.width;
        for (U px = 0; px < l.width; px += 4) {
            const U x = p.x_blocks + (format == 6 ? px : px / 4);
            const U offset = l.tiled ? U(gf::TiledOffset2D(x, y, p.pitch_blocks, log))
                                     : y * p.row_bytes + (x << log);
            const auto* source = src + p.offset + offset;
            if constexpr (format == 6) {
                // Xenos tiled RGBA keeps the low two x bits contiguous.
                row.write(source, dest + px);
            } else {
                B block[1 << log];
                gf::Rgba rgba[16];
                std::memcpy(block, source, sizeof(block));
                gf::SwapEndian(block, sizeof(block), l.endian);
                gf::DecodeBlock(format, block, rgba);
                for (U r = 0; r < 4; ++r)
                    row.write(rgba + 4 * r, dest + r * l.width + px);
            }
        }
    }
}
#endif

// Only for the validated, mapped base level used by AttachDiffuse.
// Rebuild the complete layout from the fetch even on a cache invalidation.
inline bool Expand(const B* src, const U (&fetch)[6], render::Texture& out, U maxSize) {
#if ((defined(__aarch64__) && defined(__ARM_NEON)) || defined(__SSSE3__)) && \
    defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    const auto l = gf::ReadFetchLayout(fetch);
    gf::FormatInfo info{};
    if (!src || l.dimension != 1 || l.width > maxSize || l.height > maxSize ||
        !gf::GetFormatInfo(l.format, info)) return false;
    const auto p = gf::PlaceLevel(l, info, 0);
    if (!(l.width & 3) && ((l.format == 6 && !(p.x_blocks & 3)) ||
                           (gf::IsBlockCompressed(l.format) && !(l.height & 3)))) {
        out.width = l.width;
        out.height = l.height;
        out.format = l.format;
        out.mips.clear();
        out.rgba.resize(l.width * l.height);
        switch (l.format) {
            case 6:  decode<6>(src, l, p, out.rgba.data()); return true;
            case 18: decode<18>(src, l, p, out.rgba.data()); return true;
            case 19: decode<19>(src, l, p, out.rgba.data()); return true;
            case 20: decode<20>(src, l, p, out.rgba.data()); return true;
            case 49: decode<49>(src, l, p, out.rgba.data()); return true;
        }
    }
#endif
    return gf::DecodeTextureLevels(src, nullptr, fetch, out, maxSize);
}
} // namespace band3::nx2::atlas
