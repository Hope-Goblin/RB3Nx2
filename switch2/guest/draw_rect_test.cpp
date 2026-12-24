// SPDX-License-Identifier: GPL-2.0-only
// C++23 host test with draw_rect.cpp, ../guestmem/arena.cpp, and the five
// src/Render sources listed in switch2/sources.txt. Enable assertions.
#include "draw_rect.h"
#include "../guestmem/arena.h"
#include "../image/xex.h"
#include "src/Render/guest_formats.h"
#include "src/Render/soft_raster.h"
#include <bit>
#include <cassert>
#include <cstdio>
#include <limits>

using namespace band3;
using U = std::uint32_t;
namespace {
constexpr U rnd = 0x10000, rect = 0x10105, mat = 0x10200, tex = 0x10300, d3d = 0x10400;
constexpr U left = 0x10500, right = 0x10510, below = 0x10520, fetch = d3d + 0x1c;
constexpr U physical = 0x70000;
std::vector<U> raster(const render::FrameCapture& frame) {
    render::RasterOptions o;
    o.width = 8;
    o.height = 4;
    o.msaa = 1;
    o.post = o.gamma = o.lighting = o.filtering = o.texture_passes = false;
    std::vector<U> pixels;
    auto stats = render::Rasterize(frame, o, pixels);
    assert(stats.pixels && stats.triangles == 2 && pixels.size() == 32);
    return pixels;
}
}

int main() {
    nx2::guestmem::Arena memory;
    assert(memory.Reserve() && memory.Commit(rnd, 4096) && memory.CommitPhysical(physical, 4096));
    auto put = [&](U at, U value) {
        auto p = memory.Translate(at, 4);
        assert(p);
        for (int i = 0; i < 4; ++i) p[i] = std::uint8_t(value >> (24 - i * 8));
    };
    auto f = [&](U at, float v) { put(at, std::bit_cast<U>(v)); };
    auto vec = [&](U at, float a, float b, float c, float d) {
        f(at, a); f(at + 4, b); f(at + 8, c); f(at + 12, d);
    };
    put(rnd + 0x3c, 1280);
    put(rnd + 0x40, 720);
    vec(rect, 0, 0, 1280, 720);
    vec(left, 1, 0, 0, 1);
    vec(right, 0, 1, 0, 1);
    vec(below, 0, 0, 1, 1);
    render::FrameCapture frame{};
    auto draw = [&](U material, U c = 0, U c1 = 0, U c2 = 0) {
        return nx2::CaptureRect(memory, frame, rnd, rect, material, 6, c, c1, c2);
    };
    assert(draw(0, left, right, below));
    auto& v = frame.draws[0].geom->verts;
    assert(v.size() == 4 && v[0].pos[0] == -1 && v[2].pos[1] == -1);
    assert(v[0].color == 0xff0000ff && v[3].color == v[0].color);
    assert(v[1].color == 0xff00ff00 && v[2].color == v[1].color);
    auto ramp = raster(frame);
    assert((ramp[0] & 255) > (ramp[7] & 255) && (ramp[0] & 0xff00) < (ramp[7] & 0xff00));
    frame.draws.clear();
    assert(draw(0, left, 0, below));
    auto& vertical = frame.draws.back().geom->verts;
    assert(vertical[1].color == vertical[0].color && vertical[2].color == 0xffff0000);
    auto down = raster(frame);
    assert((down[0] & 255) > (down[24] & 255));

    frame.draws.clear();
    put(mat + 0x28, 1);
    vec(mat + 0x2c, 0.5f, 1.5f, -1, 1);
    put(mat + 0x44, 4);
    vec(mat + 0x4c, 2, .25f, 0, 0);
    vec(mat + 0x5c, .5f, 3, 0, 0);
    vec(mat + 0x7c, .25f, .5f, 0, 0);
    assert(draw(mat, 0xdeadbeef, 0xdeadbeef));
    const auto& material = frame.draws[0];
    assert(material.mesh == mat && material.prelit && material.rect_shader == 6);
    assert(material.geom->verts[2].uv[0] == 1.75f && material.geom->verts[2].uv[1] == 3.25f);
    for (auto& vertex : material.geom->verts) assert(vertex.color == 0xff00ff80);
    assert((raster(frame)[0] & 0xffffff) == 0xff80);
    frame.draws.clear();

    put(mat + 0x44, 0);
    memory.Translate(mat + 0x9a, 1)[0] = 1;
    put(mat + 0x94, tex);
    put(tex + 0x78, d3d);
    put(fetch, 1u << 22);
    put(fetch + 8, 1 | (1u << 13));
    put(fetch + 12, render::guest_format::kIdentitySwizzle << 1);
    put(fetch + 16, 1 << 6);
    put(fetch + 20, 1 << 9 | 0x80000); // Mips are deliberately unmapped.
    auto* pixels = memory.TranslatePhysical(physical, 512);
    pixels[0] = pixels[3] = 255;
    pixels[5] = pixels[7] = 255;
    pixels[258] = pixels[259] = 255;
    pixels[260] = pixels[261] = pixels[262] = pixels[263] = 255;
    for (U addr : {physical, 0xa0070000u, 0xc0070000u, 0xe006f000u}) {
        frame.draws.clear();
        put(fetch + 4, addr | 6);
        assert(draw(mat));
        auto& image = *frame.draws.back().tex;
        assert(image.width == 2 && image.height == 2 && image.mips.empty());
        assert((image.rgba == std::vector<U>{0xff0000ff, 0xff00ff00, 0xffff0000, 0xffffffff}));
        auto screen = raster(frame);
        assert((screen[0] & 0xffffff) == 0xff && (screen[31] & 0xffffff) == 0xffffff);
    }
    pixels[0] = 0;
    assert(frame.textured == 4 && frame.draws[0].tex->rgba[0] == 0xff0000ff);
    // Linear BC1, with the first RGB565 endpoint red.
    put(fetch + 4, physical | 18);
    put(fetch + 8, 3 | (3u << 13));
    std::fill_n(pixels, 8, 0);
    pixels[1] = 0xf8;
    assert(draw(mat) && frame.draws.back().tex->rgba[15] == 0xff0000ff);
    put(fetch, (1u << 31) | (1u << 22));
    assert(!draw(mat)); // tiled BC1 needs more than the committed physical page
    assert(memory.CommitPhysical(physical + 4096, 4096));
    put(fetch + 8, 7 | (3u << 13));
    const U offset = render::guest_format::TiledOffset2D(1, 0, 8, 3);
    pixels[offset] = 0xe0;
    pixels[offset + 1] = 0x07;
    assert(draw(mat) && frame.draws.back().tex->rgba[7] == 0xff00ff00);
    put(fetch, 1u << 22);
    put(fetch + 4, physical | 63);
    assert(!draw(mat));
    put(fetch + 4, 0x20070006);
    assert(!draw(mat)); // invalid raw physical address must not wrap
    put(fetch + 4, physical | 6);
    put(fetch + 8, 4095 | (4095u << 13));
    assert(!draw(mat));
    assert(frame.draws.size() == 3 && frame.textured == 6);
    assert(!draw(0xffffffff) && !draw(0, 0x10ff8) && !draw(0, left, 0xfffffffd));
    f(rect, std::numeric_limits<float>::quiet_NaN());
    assert(!draw(0));
    f(rect, 0);
    put(rnd + 0x40, 0);
    assert(!draw(0));
    put(rnd + 0x40, 720);
    put(fetch + 8, 1 | (1u << 13));
    // The two image views alias the same host dispatch slots. Populate a
    // synthetic table with otherwise valid objects so each exclusion matters.
    constexpr U table = nx2::image::kImageBase + nx2::image::kImageSize;
    constexpr U tableEnd = table + 2 * (nx2::image::kCodeSize + 65536);
    assert(memory.Commit(table - 16, 0x410) && memory.Commit(tableEnd - 16, 32));
    put(table + 0x3c, 1280);
    put(table + 0x40, 720);
    vec(table + 0x100, 0, 0, 1280, 720);
    put(table + 0x200 + 0x78, d3d);
    std::copy_n(memory.Translate(d3d, 0x34), 0x34, memory.Translate(table + 0x300, 0x34));
    for (U bias : {0u, 0x10000000u}) {
        const U start = table + bias;
        const U end = tableEnd + bias;
        assert(!nx2::CaptureRect(memory, frame, start, rect, 0, 6, 0, 0, 0));
        assert(!nx2::CaptureRect(memory, frame, rnd, start + 0x100, 0, 6, 0, 0, 0));
        assert(!draw(start) && !draw(0, start) && !draw(0, left, start));
        assert(!draw(0, start - 8) && !draw(0, end - 8));
        assert(draw(0, start - 16) && draw(0, end));
        put(mat + 0x94, start + 0x200);
        assert(!draw(mat));
        put(mat + 0x94, tex);
        put(tex + 0x78, start + 0x300);
        assert(!draw(mat));
        put(tex + 0x78, d3d);
        assert(draw(mat));
    }
    // Eight distinct 1024x1024 images account for the full frame budget.
    frame.draws.resize(8);
    for (auto& d : frame.draws) {
        auto image = std::make_shared<render::Texture>();
        image->rgba.resize(1024 * 1024);
        d.tex = std::move(image);
    }
    assert(!draw(mat));
    frame.draws.back().tex = frame.draws.front().tex; // one shared atlas
    assert(draw(mat));
    frame.draws.resize(4096);
    assert(!draw(0) && frame.draws.size() == 4096);
    std::puts("PASS DrawRect guest spans, gradients, material color, UVs, RGBA aliases, BC1 and software raster");
}
