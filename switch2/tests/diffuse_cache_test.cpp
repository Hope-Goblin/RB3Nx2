// SPDX-License-Identifier: GPL-2.0-only
// C++23, assertions enabled. Link guest/draw_rect.cpp, guestmem/arena.cpp,
// and the five Render objects in switch2/sources.txt.
#include "guest/draw_rect.h"
#include "guest/draw_atlas.h"
#include "guest/capture_equal.h"
#include "guestmem/arena.h"
#include "src/Render/guest_formats.h"
#include "src/Render/frame_compose.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstring>

using namespace band3;
using U = std::uint32_t;
namespace gf = render::guest_format;
static void testAtlas() {
    // Include all channel selections, the packed mip tail, a tile crossing
    // both axes, partial edge blocks, and deliberately unaligned input.
    std::vector<std::uint8_t> bytes((2u << 20) + 1);
    U seed = 0x17435689;
    for (auto& b : bytes) {
        seed = seed * 1664525u + 1013904223u;
        b = std::uint8_t(seed >> 24);
    }
    render::Texture expected, actual;
    auto check = [&](U format, U endian, U swizzle, U mode, U w, U h) {
        U fetch[] = {(((w + 31) / 32) << 22) | ((mode & 1) << 31), format | (endian << 6),
                     (w - 1) | ((h - 1) << 13), swizzle << 1, 0, (1 << 9) | ((mode & 2) << 10)};
        const U size = gf::BaseLevelBytes(fetch);
        assert(size && size < bytes.size());
        const auto* p = bytes.data() + 1;
        assert(gf::DecodeTextureLevels(p, nullptr, fetch, expected));
        assert(nx2::atlas::Expand(p, fetch, actual, 4096));
        assert(expected.width == actual.width && expected.height == actual.height);
        assert(expected.format == actual.format && expected.rgba == actual.rgba && actual.mips.empty());
    };
    for (U format : {6, 18, 19, 20, 49}) for (U endian = 0; endian < 4; ++endian) {
        for (U swizzle = 0; swizzle < 4096; ++swizzle)
            check(format, endian, swizzle, swizzle & 3, 4, 4);
        for (U mode = 0; mode < 4; ++mode) for (U swizzle : {gf::kIdentitySwizzle, 0xabcU}) {
            check(format, endian, swizzle, mode, 132, 140);
            check(format, endian, swizzle, mode, 16, 96);
            check(format, endian, swizzle, mode, 96, 16);
            check(format, endian, swizzle, mode, 73, 61);
            check(format, endian, swizzle, mode, 72, 61);
        }
    }
    std::puts("PASS 82720 exact atlas comparisons, endian, swizzle, tile, packed tail and edges");
}
int main(int argc, char**) {
    testAtlas();
    // Validate the snapshot comparator across unaligned buffers, vector
    // boundaries and a final short tail. Every single-byte change matters.
    std::array<std::uint8_t, 4161> a{}, b{};
    for (U size : {1, 15, 16, 17, 63, 64, 65, 255, 256, 257, 2047, 2048, 2049, 4159}) {
        auto* x = a.data() + 1;
        auto* y = b.data() + 2;
        assert(nx2::CaptureBytesEqual(x, y, size));
        for (U i = 0; i < size; ++i) {
            x[i] = std::uint8_t(1u << (i % 8));
            assert(!nx2::CaptureBytesEqual(x, y, size));
            x[i] = 0;
        }
    }
    std::puts("PASS exact snapshot equality, unaligned rows, tails and individual byte changes");
    nx2::guestmem::Arena arena;
    constexpr U tex = 0x10000, descriptor = tex + 0x100, fetch = descriptor + 0x1c;
    constexpr U base = 0x200000, maxBytes = 40u << 20;
    assert(arena.Reserve() && arena.Commit(tex, 4096));
    assert(arena.CommitPhysical(base, 24u << 20));
    auto put = [&](U at, U value) {
        auto* p = arena.Translate(at, 4);
        assert(p);
        for (U i = 0; i < 4; ++i) p[i] = std::uint8_t(value >> (24 - 8 * i));
    };
    put(tex + 0x78, descriptor);
    auto atlas = [&](U addr, U size) {
        U words[]{(size >> 5) << 22, addr | 18, (size - 1) | ((size - 1) << 13),
                  gf::kIdentitySwizzle << 1, 0, 1 << 9};
        for (U i = 0; i < 6; ++i) put(fetch + i * 4, words[i]);
        return gf::BaseLevelBytes(words);
    };
    render::FrameCapture frame;
    auto capture = [&] {
        render::DrawItem item;
        assert(nx2::AttachDiffuse(arena, frame, tex, item) && item.tex);
        return item.tex;
    };
    nx2::ClearDiffuseCache();
    const auto bytes = atlas(base, 1024);
    assert(bytes == 0x80000);
    auto* raw = arena.TranslatePhysical(base, bytes);
    assert(raw);
    std::memset(raw, 0, bytes);
    raw[1] = 0xf8;
    const auto original = capture();
    assert(original->rgba.front() == 0xff0000ff);
    for (int i = 0; i < 24; ++i) {
        auto decoded = capture();
        assert(decoded == original);
        frame.draws.emplace_back().tex = decoded;
    }
    auto stats = nx2::GetDiffuseCacheStats();
    assert(stats.entries == 1 && stats.hits == 24 && stats.misses == 1);
    assert(stats.bytes == bytes + original->rgba.size() * sizeof(U));
    frame.draws.clear();
    assert(capture() == original);
    // Change only the last BC1 block. Previously captured images must survive
    // cache replacement and must never see the new texels.
    raw[bytes - 8] = 0xe0;
    raw[bytes - 7] = 0x07;
    const auto changed = capture();
    assert(changed != original && changed->rgba.back() == 0xff00ff00);
    assert(original->rgba.back() == 0xff000000 && capture() == changed);
    // Same data and row pitch, different displayed width.
    put(fetch + 8, 1019 | (1023u << 13));
    const auto narrow = capture();
    assert(narrow != changed && narrow->width == 1020);
    atlas(base, 1024);
    assert(capture() == changed);
    // A cached descriptor cannot grant access to pages that were unmapped.
    assert(arena.Decommit(0xa0000000u + base + bytes - 4096, 4096));
    render::DrawItem failed;
    assert(!nx2::AttachDiffuse(arena, frame, tex, failed) && !failed.tex);
    assert(arena.CommitPhysical(base + bytes - 4096, 4096));
    // Restoring the mapping cannot revive a cached, now-different tail.
    const auto restored = capture();
    assert(restored != changed && restored->rgba.back() == 0xff000000);
    assert(changed->rgba.back() == 0xff00ff00);
    nx2::ClearDiffuseCache();
    // Two full scans of the same 36 MiB working set. The old 24 MiB
    // cache thrashed even though the decoded frame fit its 32 MiB cap.
    nx2::TrackCaptureFrame(frame);
    for (U i = 0; i < 8; ++i) {
        atlas(base + bytes * i, 1024);
        auto image = capture();
        frame.draws.emplace_back().tex = std::move(image);
        assert(nx2::GetDiffuseCacheStats().bytes <= maxBytes);
    }
    for (U i = 0; i < 8; ++i) {
        atlas(base + bytes * i, 1024);
        assert(capture() == frame.draws[i].tex);
    }
    stats = nx2::GetDiffuseCacheStats();
    assert(stats.entries == 8 && stats.misses == 8 && stats.hits == 8);
    // Repeated draws of the same image count once. A fresh buffer and
    // interleaved outfit checks must retain the eight distinct identities.
    frame.draws.resize(24);
    for (int i=8; i<24; ++i) frame.draws[i].tex = frame.draws[i%8].tex;
    for (int i=0; i<65544; ++i) {
        if (i == 12) {
            render::FrameCapture outfit;
            render::DrawItem layer;
            assert(nx2::AttachDiffuse(arena, outfit, tex, layer) && layer.tex);
        }
        if (i == 18) nx2::TrackCaptureFrame(frame);
        atlas(base + bytes * (i%8), 1024);
        assert(capture() == frame.draws[i%8].tex);
    }
    // Exceeding the frame limit is rejected before changing the LRU.
    atlas(base + bytes * 8, 1024);
    assert(!nx2::AttachDiffuse(arena, frame, tex, failed) && !failed.tex);
    // The venue reached 32 MiB before the notes. Borrow from the unused
    // geometry pool only for a registered, live, post-boundary overlay.
    frame.proc_cmds=render::kProcWorld;
    frame.post_boundary=U(frame.draws.size());
    assert(!nx2::AttachDiffuse(arena, frame, tex, failed));
    nx2::BeginTrackOverlay(frame);
    auto ninth=capture();
    assert(ninth && nx2::GetDiffuseCacheStats().trackTextureBorrows==1);
    frame.draws.emplace_back().tex=ninth;
    assert(nx2::FitsMeshBudget(frame,28u<<20));
    assert(!nx2::FitsMeshBudget(frame,(28u<<20)+1));
    assert(nx2::GetDiffuseCacheStats().trackBudgetMisses==1);
    assert(capture()==ninth);
    nx2::TrackCaptureFrame(frame);
    assert(!nx2::AttachDiffuse(arena,frame,tex,failed));
    frame.proc_cmds=render::kProcPost;
    frame.post_boundary=U(frame.draws.size());
    nx2::BeginTrackOverlay(frame);
    assert(!nx2::AttachDiffuse(arena,frame,tex,failed));
    frame.post_boundary=render::FrameCapture::kNoPost;
    frame.proc_cmds=0;
    std::puts("PASS full venue, bounded overlay borrowing, combined cap, reset and post isolation");
    frame.draws.resize(8);
    auto first = frame.draws.front().tex;
    frame.draws.clear();
    nx2::TrackCaptureFrame(frame);
    capture(); // Nine atlases need 40.5 MiB, so the oldest gets evicted.
    assert(nx2::GetDiffuseCacheStats().entries == 8);
    atlas(base, 1024);
    assert(capture() != first && first->rgba.front() == 0xff0000ff);
    frame.draws.clear();
    nx2::ClearDiffuseCache();
    for (U i = 0; i < 800; ++i) {
        atlas(base + 4096 * i, 32);
        capture();
    }
    stats = nx2::GetDiffuseCacheStats();
    assert(stats.entries == 768 && stats.misses == 800 && stats.bytes <= maxBytes);
    // Evicting old descriptors must leave every surviving lookup valid,
    // even after collision chains move. Revisit in a different order.
    for (U i = 0; i < 768; ++i) {
        atlas(base + 4096 * (32 + (i * 73) % 768), 32);
        capture();
    }
    stats = nx2::GetDiffuseCacheStats();
    assert(stats.entries == 768 && stats.misses == 800 && stats.hits == 768);
    nx2::ClearDiffuseCache();
    // Fast mode retains forty-two 4.5 MiB snapshots across scene passes.
    // Adding just one more must not force every atlas to be decoded again.
    nx2::expandedCaptureCaches = true;
    constexpr U fastBytes = 192u << 20, kept = 42;
    auto scan = [&](U count) {
        nx2::TrackCaptureFrame(frame);
        for (U i = 0; i < count; ++i) {
            if (i == 8) nx2::TrackCaptureFrame(frame);
            atlas(base + bytes * i, 1024);
            auto image = capture();
            assert(capture() == image);
            assert(nx2::GetDiffuseCacheStats().bytes <= fastBytes);
        }
    };
    scan(kept);
    scan(kept);
    stats = nx2::GetDiffuseCacheStats();
    assert(stats.entries == kept && stats.bytes == kept * (bytes + (4u << 20)) && stats.misses == kept);
    for (int pass = 0; pass < 6; ++pass) scan(kept + 1);
    stats = nx2::GetDiffuseCacheStats();
    assert(stats.entries == kept && stats.misses <= kept + 6 * (kept + 1) / 5);
    auto retained = capture();
    auto* lastBlock = arena.TranslatePhysical(base + bytes * (kept + 1) - 8, 8);
    assert(lastBlock);
    lastBlock[0] = 0xe0;
    lastBlock[1] = 0x07;
    assert(capture()->rgba.back() == 0xff00ff00 && retained->rgba.back() == 0xff000000);
    nx2::ClearDiffuseCache();
    // Fast mode samples block-compressed art once it has stayed the same for
    // eight frames. Replacing it is seen at once, a small edit within 24
    // frames. A second draw in the same frame costs nothing. Other formats
    // keep the exact comparison on every draw.
    nx2::ClearDiffuseCache();
    nx2::expandedCaptureCaches = true;
    frame.draws.clear();
    atlas(base, 1024);
    for (U i = 0; i < bytes; ++i) raw[i] = std::uint8_t(i * 7 + (i >> 9));
    auto settled = capture();
    auto next = [&] { nx2::TrackCaptureFrame(frame); return capture(); };
    for (int i = 0; i < 40; ++i) {
        assert(next() == settled && capture() == settled);
    }
    stats = nx2::GetDiffuseCacheStats();
    assert(stats.sampled >= 30 && stats.sampled <= 40 && stats.comparedBytes <= 22ull * bytes && stats.misses == 1);
    raw[bytes / 2 + 24] ^= 0xff;
    int frames = 1;
    while (next() == settled) assert(++frames <= 24);
    settled = capture();
    for (int i = 0; i < 12; ++i) assert(next() == settled);
    for (U i = 0; i < bytes; ++i) raw[i] = std::uint8_t(raw[i] + 13);
    assert(next() != settled);
    settled = capture();
    for (int i = 0; i < 12; ++i) assert(next() == settled);
    // The Animated mode never relies on a sample.
    nx2::expandedCaptureCaches = false;
    raw[bytes / 2 + 24] ^= 0xff;
    assert(next() != settled);
    nx2::ClearDiffuseCache();
    std::puts("PASS sampled checks of settled art, replacement, small edits and the exact mode");
    assert(!nx2::expandedCaptureCaches);
    std::puts("PASS Fast cache cap, adjacent passes, cyclic reuse and live mutation");
    // A texture-heavy stage and a light mesh list. The track, meters and
    // song title come last and must find room behind a full world.
    nx2::expandedCaptureCaches=true;
    nx2::TrackCaptureFrame(frame);
    constexpr U MiB=1u<<20;
    for (U i=0; i<24; ++i) {
        atlas(base+bytes*i,1024);
        auto image=capture();
        frame.draws.emplace_back().tex=image;
        if (i==7) assert(nx2::FitsMeshBudget(frame,32*MiB) && !nx2::FitsMeshBudget(frame,32*MiB+1)); // one allocation
    }
    assert(nx2::GetDiffuseCacheStats().worldTextureBorrows==16);
    atlas(base+bytes*24,1024);
    assert(!nx2::AttachDiffuse(arena,frame,tex,failed));
    assert(nx2::GetDiffuseCacheStats().worldBudgetMisses==1);
    // 96 MiB of textures leave 48 of the world's 144 MiB for geometry.
    auto solid=std::make_shared<render::Geometry>();
    solid->indices.resize(12*MiB);
    frame.draws.emplace_back().geom=solid;
    assert(nx2::FitsMeshBudget(frame,24*MiB));
    assert(!nx2::FitsMeshBudget(frame,24*MiB+1));
    render::FrameCapture unrelated=frame;
    assert(!nx2::FitsMeshBudget(unrelated,0)); // no borrowing by temporary outfit passes
    frame.proc_cmds=render::kProcWorld;
    frame.post_boundary=U(frame.draws.size());
    nx2::BeginTrackOverlay(frame);
    for (U i=24; i<32; ++i) {
        atlas(base+bytes*i,1024);
        auto image=capture();
        frame.draws.emplace_back().tex=image;
    }
    atlas(base+bytes*32,1024);
    assert(!nx2::AttachDiffuse(arena,frame,tex,failed));
    assert(nx2::GetDiffuseCacheStats().trackTextureBorrows==8);
    assert(nx2::FitsMeshBudget(frame,32*MiB)); // 128 and 24, of 192
    // A previously registered overflow must not carry into another frame.
    nx2::TrackCaptureFrame(unrelated);
    assert(!nx2::FitsMeshBudget(frame,0));
    frame={};
    nx2::ClearDiffuseCache();
    std::puts("PASS Fast 96 MiB venue, 128 MiB with HUD, shared caps and isolation");
    // These page offsets place three 32x32 descriptors on the last two
    // hash slots. Replace the first in place and recheck the wrapped chain.
    constexpr std::array<U, 3> pages{475, 1440, 1854};
    std::array<std::shared_ptr<const render::Texture>, 3> originals;
    for (U i = 0; i < pages.size(); ++i) {
        atlas(base + 4096 * pages[i], 32);
        originals[i] = capture();
    }
    atlas(base + 4096 * pages[0], 32);
    *arena.TranslatePhysical(base + 4096 * pages[0], 1) ^= 0x01;
    assert(capture() != originals[0]);
    for (U i = 1; i < pages.size(); ++i) {
        atlas(base + 4096 * pages[i], 32);
        assert(capture() == originals[i]);
    }
    stats = nx2::GetDiffuseCacheStats();
    assert(stats.entries == 3 && stats.misses == 4 && stats.hits == 2);
    nx2::ClearDiffuseCache();
    stats = nx2::GetDiffuseCacheStats();
    assert(!stats.entries && !stats.bytes && !stats.hits && !stats.misses);
    assert(original->rgba.front() == 0xff0000ff && changed->rgba.back() == 0xff00ff00);
    std::puts("PASS atlas reuse, descriptor changes, mutation, decommit, byte and entry eviction, teardown");
    if (argc > 1) {
        atlas(base, 1024);
        std::array<double, 17> cold{}, warm{};
        using Clock = std::chrono::steady_clock;
        for (std::size_t i = 0; i < cold.size(); ++i) {
            nx2::ClearDiffuseCache();
            auto start = Clock::now();
            auto first = capture();
            auto mid = Clock::now();
            auto second = capture();
            auto end = Clock::now();
            assert(first == second);
            cold[i] = std::chrono::duration<double, std::micro>(mid - start).count();
            warm[i] = std::chrono::duration<double, std::micro>(end - mid).count();
        }
        std::sort(cold.begin(), cold.end());
        std::sort(warm.begin(), warm.end());
        std::printf("Median synthetic 1024x1024 BC1 atlas, 17 runs, %.1f us cold, %.1f us warm\n",
                    cold[8], warm[8]);
    }
    nx2::ClearDiffuseCache();
}
