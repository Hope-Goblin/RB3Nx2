// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "src/Render/scene_capture.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <memory>
#include <new>

namespace band3::nx2 {
#if defined(__GNUC__) || defined(__clang__)
namespace movie_detail {
// Linear byte rows, validated by DecodeMoviePlanes. No guest address is
// retained after conversion. Chroma must be half-size in both dimensions.
struct Plane {
    const std::uint8_t* bytes;
    std::size_t stride;
    const std::uint8_t* row(std::uint32_t y) const { return bytes + y * stride; }
};
using Byte4 = std::uint8_t __attribute__((vector_size(4)));
using Int4 = std::int32_t __attribute__((vector_size(16)));
using Float4 = float __attribute__((vector_size(16)));
inline Float4 samples(const std::uint8_t* p) {
    Byte4 bytes;
    std::memcpy(&bytes, p, sizeof(bytes));
    return __builtin_convertvector(__builtin_convertvector(bytes, Int4), Float4);
}
inline Int4 rounded(Float4 v) {
    v += .5f;
    v = v < 0.f ? Float4{} : v;
    v = v > 255.f ? Float4{255.f,255.f,255.f,255.f} : v;
    return __builtin_convertvector(v, Int4);
}
// Identical operation order to the scalar MovieRgb below. Build with
// -ffp-contract=off so an FMA cannot move a channel across a rounding tie.
inline void rgba4(std::uint32_t* out, const std::uint8_t* luma, Float4 cr, Float4 cb) {
    const Float4 a = samples(luma) * 1.16412353515625f;
    const auto r = rounded(a + cr * 1.595794677734375f - .8706550598144531f * 255);
    const auto g = rounded(a - cr * .8134765625f - cb * .391448974609375f +
                           .5297050476074219f * 255);
    const auto b = rounded(a + cb * 2.017822265625f - 1.0816688537597656f * 255);
    const Int4 rgba = (r | (g << 8) | (b << 16)) | -16777216;
    std::memcpy(out, &rgba, sizeof(rgba));
}
struct ChromaLine {
    const std::uint8_t *a, *b;
    Float4 prev, current;
    Float4 vertical(std::uint32_t x) const {
        return (samples(a+x) * 3.f + samples(b+x)) * .25f;
    }
    ChromaLine(Plane plane, std::uint32_t nearRow, std::uint32_t farRow, std::uint32_t first)
        : a(plane.row(nearRow)), b(plane.row(farRow)) {
        current = vertical(first);
        prev = first ? vertical(first-4) : __builtin_shufflevector(current, current, 0, 0, 0, 0);
    }
    struct Pair { Float4 lo, hi; };
    Pair expand(std::uint32_t x, std::uint32_t width) {
        const Float4 next = x+8 < width ? vertical(x/2+4) :
            __builtin_shufflevector(current, current, 3, 3, 3, 3);
        const auto left = __builtin_shufflevector(prev, current, 3, 4, 5, 6);
        const auto right = __builtin_shufflevector(current, next, 1, 2, 3, 4);
        const auto even = (current * 3.f + left) * .25f;
        const auto odd = (current * 3.f + right) * .25f;
        prev = current;
        current = next;
        return {__builtin_shufflevector(even, odd, 0, 4, 1, 5),
                __builtin_shufflevector(even, odd, 2, 6, 3, 7)};
    }
};
// A 128-pixel monochrome run uses 64 chroma texels and, at each
// interior edge, one extra texel for bilinear interpolation. Check both
// chroma planes and both source rows. No texel outside the run is assumed
// neutral and nothing is cached by movie address or frame number.
inline bool neutralRun(const std::uint8_t* p, std::uint32_t x, std::uint32_t width) {
    static constexpr auto neutral = [] {
        std::array<std::uint8_t,64> bytes{};
        bytes.fill(128);
        return bytes;
    }();
    p += x/2;
    return p[0]==128 && (!x || p[-1]==128) && (x+128==width || p[64]==128) &&
           !std::memcmp(p,neutral.data(),neutral.size());
}

inline void convertNeutral(const std::uint8_t* src, std::uint32_t* dst) {
    // MovieRgb at Cr=Cb=128 has a slight channel bias, even at black.
    // A conventional grayscale conversion would change the actual image.
    static constexpr auto colors = [] {
        std::array<std::uint32_t,256> table{};
        auto byte = [](float c) { return std::uint32_t(std::clamp(c + .5f, 0.f, 255.f)); };
        for (std::uint32_t i=0; i<table.size(); ++i) {
            const float a = 1.16412353515625f * i;
            const auto r = byte(a + 1.595794677734375f * 128 - .8706550598144531f * 255);
            const auto g = byte(a - .8134765625f * 128 - .391448974609375f * 128 +
                                .5297050476074219f * 255);
            const auto b = byte(a + 2.017822265625f * 128 - 1.0816688537597656f * 255);
            table[i] = 0xff000000u | (b << 16) | (g << 8) | r;
        }
        return table;
    }();
    if (src[0]==src[127] && !std::memcmp(src,src+1,127))
        std::fill_n(dst,128,colors[src[0]]);
    else
        for (unsigned i=0; i<128; ++i) dst[i]=colors[src[i]];
}

// Pixel centers in 4:2:0 have quarter-texel coordinates. Both interpolation
// steps are exact binary fractions. Repeat the first/last sample at edges
// instead of reading outside the row or relying on padded storage.
inline void convert420(Plane y, Plane cr, Plane cb, std::uint32_t width, std::uint32_t height,
                       std::uint32_t* dst) {
    for (std::uint32_t row=0; row<height; ++row) {
        const auto nearRow = row/2;
        const auto farRow = (row&1) ? std::min(nearRow+1, height/2-1) : (row ? nearRow-1 : 0u);
        const auto* src = y.row(row);
        for (std::uint32_t x=0; x<width; ) {
            if (x+128<=width && neutralRun(cr.row(nearRow),x,width) &&
                neutralRun(cb.row(nearRow),x,width) && neutralRun(cr.row(farRow),x,width) &&
                neutralRun(cb.row(farRow),x,width)) {
                convertNeutral(src+x,dst+x);
                x+=128;
                continue;
            }
            // Keep both true neighbors when resuming the normal converter.
            ChromaLine r(cr,nearRow,farRow,x/2), b(cb,nearRow,farRow,x/2);
            const auto end=std::min(x+128,width);
            for (; x<end; x+=8) {
                const auto red = r.expand(x,width), blue = b.expand(x,width);
                rgba4(dst+x,src+x,red.lo,blue.lo);
                rgba4(dst+x+4,src+x+4,red.hi,blue.hi);
            }
        }
        dst += width;
    }
}
} // namespace movie_detail
#endif

// Bake the three already decoded movie planes into one back-buffer texture.
// Sample chroma at the luma pixel centers with bilinear filtering and clamp.
inline bool DecodeMovie(render::DrawItem& item, const render::Texture& cr,
                        const render::Texture& cb) {
    auto valid = [](const render::Texture& p) {
        return p.width && p.height && p.width <= 4096 && p.height <= 4096 &&
               p.width * p.height <= 8u * 1024 * 1024 &&
               p.rgba.size() == p.width * p.height;
    };
    if (!render::IsMovie(item) || item.target || !item.tex || !valid(*item.tex) ||
        !valid(cr) || !valid(cb) || cr.width != cb.width || cr.height != cb.height)
        return false;
    const auto& y = *item.tex;
    std::shared_ptr<render::Texture> out;
    try {
        out = std::make_shared<render::Texture>();
        out->rgba.resize(y.rgba.size());
    } catch (const std::bad_alloc&) {
        return false;
    }
    out->width = y.width;
    out->height = y.height;
    out->format = 6; // Xenos k_8_8_8_8
    auto byte = [](float c) { return std::uint32_t(std::clamp(c + .5f, 0.f, 255.f)); };
    const float sx = float(cr.width) / y.width, sy = float(cr.height) / y.height;
    for (std::uint32_t row = 0; row < y.height; ++row) {
        const float v = std::clamp((row + .5f) * sy - .5f, 0.f, float(cr.height - 1));
        const auto top = std::uint32_t(v) * cr.width;
        const auto bot = std::min(std::uint32_t(v) + 1, cr.height - 1) * cr.width;
        const float fy = v - std::uint32_t(v);
        for (std::uint32_t x = 0; x < y.width; ++x) {
            const float u = std::clamp((x + .5f) * sx - .5f, 0.f, float(cr.width - 1));
            const auto l = std::uint32_t(u), r = std::min(l + 1, cr.width - 1);
            const float fx = u - l;
            auto sample = [&](const render::Texture& p) {
                auto line = [&](std::uint32_t base) {
                    const float a = float(p.rgba[base + l] & 255);
                    return a + fx * (float(p.rgba[base + r] & 255) - a);
                };
                const float a = line(top);
                return a + fy * (line(bot) - a);
            };
            // shade.hlsli MovieRgb, scaled from normalized values to bytes.
            const auto i = row * y.width + x;
            const float a = 1.16412353515625f * (y.rgba[i] & 255);
            const float red = sample(cr), blue = sample(cb);
            const auto R = byte(a + 1.595794677734375f * red - .8706550598144531f * 255);
            const auto G = byte(a - .8134765625f * red - .391448974609375f * blue +
                                .5297050476074219f * 255);
            const auto B = byte(a + 2.017822265625f * blue - 1.0816688537597656f * 255);
            out->rgba[i] = 0xff000000u | (B << 16) | (G << 8) | R;
        }
    }
    item.tex = std::move(out);
    item.rect_shader = 6; // Plain textured quad. PackShade would convert shader 11 again.
    return true;
}
} // namespace band3::nx2
