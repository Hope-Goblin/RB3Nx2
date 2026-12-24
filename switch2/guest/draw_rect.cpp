// SPDX-License-Identifier: GPL-2.0-only
// A subset of src/Render/scene_capture.cpp's CaptureRect, MakeItem and
// GuestPixels. Only base levels and no-Z outfit targets are retained.
// All guest reads go through Arena.
#include "draw_rect.h"
#include "draw_atlas.h"
#include "capture_equal.h"
#include "movie.h"
#include "../guestmem/arena.h"
#include "../image/xex.h"
#include "src/Render/guest_formats.h"
#include "src/Render/soft_raster.h"
#include "src/Render/frame_compose.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <iterator>
#include <list>
#include <memory>
#include <new>
#include <optional>
#include <vector>

namespace band3::nx2 {
namespace {
namespace gf = render::guest_format;
using U = std::uint32_t;
using Byte = std::uint8_t;
using guestmem::Arena;
constexpr U maxDraws = 4096, maxDimension = 4096;
constexpr std::size_t maxBytes = 32u * 1024 * 1024;

const Byte* object(Arena& memory, U address, std::size_t bytes) {
    // The committed region immediately after the image holds host function
    // pointers, not title data. Check the folded span for both image views.
    constexpr std::size_t table = image::kImageBase + image::kImageSize;
    constexpr std::size_t end = table + 2ull * (image::kCodeSize + 65536);
    const auto offset = guestmem::Offset(address);
    if (offset < end && offset + bytes > table) return nullptr;
    return memory.Translate(address, bytes);
}

bool colorAt(Arena& memory, U address, U& rgba) {
    if (!address) { rgba = 0xffffffff; return true; }
    const auto* p = object(memory, address, 16);
    if (!p) return false;
    rgba = 0;
    for (int i = 0; i < 4; ++i) {
        const float c = gf::BeF32(p + i * 4);
        if (!std::isfinite(c)) return false;
        rgba |= U(std::clamp(c, 0.f, 1.f) * 255.f + 0.5f) << (8 * i);
    }
    return true;
}

const Byte* pixels(Arena& memory, U address, U bytes) {
    if (!address || !bytes || bytes > maxBytes) return nullptr;
    // GpuHost takes physical addresses or one of three guest views, with
    // the extra 4 KiB displacement in the E view handled by Arena::Translate.
    if (address >= 0xa0000000u) return memory.Translate(address, bytes);
    if (address >= guestmem::kPhysicalBytes || bytes > guestmem::kPhysicalBytes - address)
        return nullptr;
    return memory.TranslatePhysical(address, bytes);
}

// The serialized back buffer only grows until Present. Charge each draw
// once, lazily, so failed draws cost nothing and new instances, rectangles
// and particles are all accounted for without separate submission hooks.
// The texture table holds one-based draw indices, never pointers into the
// vector, so growth and moves cannot leave references to freed storage.
struct CaptureUsage {
    static constexpr std::size_t slots = 2 * maxDraws;
    static_assert((slots & (slots - 1)) == 0 && maxDraws < UINT16_MAX);
    std::array<std::uint16_t, slots> seen{}, seenGeometry{};
    const render::FrameCapture* tracked{};
    bool reusable{}, overlay{}, sharedMeshes{};
    std::size_t cursor{}, texels{}, meshBytes{}, repeatedBytes{};
    std::size_t geometry(const render::FrameCapture& frame) const {
        return meshBytes - (frame.multimesh_instances ? repeatedBytes : 0);
    }
    bool canBorrow(const render::FrameCapture& frame) const {
        return overlay && tracked == &frame && frame.proc_cmds == render::kProcWorld &&
               frame.post_boundary && frame.post_boundary <= frame.draws.size();
    }
    bool canBorrowWorld(const render::FrameCapture& frame) const {
        // A world is captured before Rnd::DoPostProcess reveals proc_cmds.
        // Keep an already extended frame drawable across an unpaired post.
        return sharedMeshes && (frame.post_boundary == render::FrameCapture::kNoPost ||
            (frame.post_boundary && frame.post_boundary <= frame.draws.size() &&
             (texels > maxBytes/sizeof(U) || meshBytes > maxBytes)));
    }

    // Deduplicate actual texture identities. The guest can overwrite an
    // atlas and sample a different image at the same address mid-frame.
    std::uint16_t& slot(const render::FrameCapture& frame, const render::Texture* p) {
        std::size_t pos = ((reinterpret_cast<std::uintptr_t>(p) >> 4) * 2654435761u) & (slots - 1);
        while (seen[pos] && frame.draws[seen[pos] - 1].tex.get() != p)
            pos = (pos + 1) & (slots - 1);
        return seen[pos];
    }

    // PackScene uploads a geometry once per pass, even when nonconsecutive
    // materials and instances use it. Keep charging every live bone palette.
    std::uint16_t& meshSlot(const render::FrameCapture& frame, const render::Geometry* p) {
        std::size_t pos = ((reinterpret_cast<std::uintptr_t>(p) >> 4) * 2654435761u) & (slots - 1);
        while (seenGeometry[pos] && frame.draws[seenGeometry[pos] - 1].geom.get() != p)
            pos = (pos + 1) & (slots - 1);
        return seenGeometry[pos];
    }
    bool samePass(const render::FrameCapture& frame, std::uint16_t index) const {
        return index && (cursor < frame.post_boundary || index > frame.post_boundary);
    }
    std::size_t meshCost(const render::FrameCapture& frame, const render::Geometry& g) {
        if (sharedMeshes && samePass(frame, meshSlot(frame, &g))) return 0;
        return g.verts.size() * sizeof(render::Vertex) + g.indices.size() * sizeof(std::uint16_t);
    }

    bool measure(const render::FrameCapture& frame) {
        if (frame.draws.size() > maxDraws) return false;
        // A temporary outfit capture can borrow this same scratch. On
        // returning to the back buffer, rebuild its prefix once.
        const bool share = expandedCaptureCaches && tracked == &frame;
        if (!reusable || tracked != &frame || cursor > frame.draws.size() || sharedMeshes != share) {
            seen.fill(0);
            sharedMeshes = share;
            if (share) seenGeometry.fill(0);
            cursor = texels = meshBytes = repeatedBytes = 0;
        }
        reusable = tracked == &frame;
        for (; cursor < frame.draws.size(); ++cursor) {
            const auto& d = frame.draws[cursor];
            if (d.tex) {
                auto& index = slot(frame, d.tex.get());
                if (!index) {
                    index = std::uint16_t(cursor + 1);
                    texels += d.tex->rgba.size();
                }
            }
            meshBytes += d.bones.size() * sizeof(render::Mat4);
            if (!d.geom) continue;
            if (sharedMeshes) {
                auto& index = meshSlot(frame, d.geom.get());
                if (samePass(frame, index)) continue;
                index = std::uint16_t(cursor + 1);
            }
            const auto size = d.geom->verts.size() * sizeof(render::Vertex) +
                              d.geom->indices.size() * sizeof(std::uint16_t);
            meshBytes += size;
            // The first multimesh can change how earlier consecutive
            // copies are charged. Keep both totals, always charging bones.
            if (!sharedMeshes && cursor && d.geom == frame.draws[cursor - 1].geom) repeatedBytes += size;
        }
        return true;
    }
};
CaptureUsage usage;
DiffuseCacheStats stats;

// What one Fast frame may hold: decoded textures, geometry and their sum. A
// draw over a limit is left out, and the track, meters and song title come
// last. On the console a crowded venue used all of an earlier 48 of 56 MiB,
// and the title and crowd meter flickered. The world's limits stay well below
// the frame's, so that the overlay always has room of its own.
struct FrameLimits { std::size_t texture, geometry, total; };
constexpr FrameLimits worldLimits{3 * maxBytes, 2 * maxBytes, 9 * maxBytes / 2};
constexpr FrameLimits overlayLimits{4 * maxBytes, 5 * maxBytes / 2, 6 * maxBytes};
bool withinBudget(const render::FrameCapture& frame, std::size_t texture,
                  std::size_t geometry, bool mesh) {
    const bool overlay = usage.canBorrow(frame);
    if (!overlay && !usage.canBorrowWorld(frame))
        return texture <= maxBytes && geometry <= maxBytes;
    // An overlay outside Fast mode only borrows between the two old pools.
    constexpr FrameLimits paired{3 * maxBytes / 2, 3 * maxBytes / 2, 2 * maxBytes};
    const auto& limit = !usage.sharedMeshes ? paired : overlay ? overlayLimits : worldLimits;
    if (texture > limit.texture || geometry > limit.geometry || texture + geometry > limit.total) {
        ++(overlay ? stats.trackBudgetMisses : stats.worldBudgetMisses);
        return false;
    }
    if (mesh && geometry > maxBytes) ++(overlay ? stats.trackMeshBorrows : stats.worldMeshBorrows);
    if (!mesh && texture > maxBytes) ++(overlay ? stats.trackTextureBorrows : stats.worldTextureBorrows);
    return true;
}

bool fits(const render::FrameCapture& frame, std::size_t count,
          const render::Texture* reused = nullptr, const render::DrawItem* incoming = nullptr) {
    constexpr auto capacity = maxBytes / sizeof(U);
    if (count > capacity || !usage.measure(frame)) return false;
    const auto current = usage.geometry(frame);
    if (usage.texels <= capacity - count && current <= maxBytes &&
        !usage.canBorrow(frame) && !usage.sharedMeshes) return true;
    const auto total = usage.texels + (reused && usage.slot(frame, reused) ? 0 : count);
    // At the texture check the incoming geometry has passed its own
    // validation, but has not been appended to the frame yet.
    std::size_t geometry = current;
    if (incoming && (usage.canBorrow(frame) || usage.sharedMeshes)) {
        geometry += incoming->bones.size() * sizeof(render::Mat4);
        if (incoming->geom) geometry += usage.meshCost(frame, *incoming->geom);
    }
    if (!incoming && (total > capacity || geometry > maxBytes)) return false;
    return withinBudget(frame, total*sizeof(U), geometry, false);
}
struct Source {
    U fetch[6]{};
    gf::FetchLayout layout{};
    gf::LevelPlace place{};
    const Byte* pixels{};
    U bytes{};
    std::size_t texels() const { return std::size_t(layout.width) * layout.height; }
};
bool readFetch(Arena& memory, const Byte* tex, Source& source) {
    if (!tex) return false;
    const auto* d3d = object(memory, gf::Be32(tex + 0x78), 0x34);
    if (!d3d) return false;
    auto& fetch = source.fetch;
    for (U i = 0; i < 6; ++i) fetch[i] = gf::Be32(d3d + 0x1c + i * 4);
    return true;
}
bool readLayout(Arena& memory, Source& source) {
    const auto& layout = source.layout = gf::ReadFetchLayout(source.fetch);
    gf::FormatInfo info{};
    if (layout.dimension != 1 || layout.width > maxDimension || layout.height > maxDimension ||
        !gf::GetFormatInfo(layout.format, info) ||
        source.texels() > maxBytes / sizeof(U)) return false;
    // A packed base can start at a nonzero x within its padded image. Refuse
    // a malformed linear row which would reach beyond the final checked row.
    const auto& place = source.place = gf::PlaceLevel(layout, info, 0);
    const U blocks = (layout.width + info.block - 1) / info.block;
    if (!layout.tiled && (place.x_blocks + blocks) * info.bpb > place.row_bytes) return false;
    source.bytes = gf::LevelBytes(layout, info, place, layout.width, layout.height);
    source.pixels = pixels(memory, layout.base_address, source.bytes);
    return source.pixels != nullptr;
}
bool getSource(Arena& memory, const Byte* tex, Source& source) {
    return readFetch(memory, tex, source) && readLayout(memory, source);
}
bool expand(const Source& source, render::DrawItem& draw) {
    try {
        auto decoded = std::make_shared<render::Texture>();
        if (!atlas::Expand(source.pixels, source.fetch, *decoded, maxDimension)) return false;
        draw.tex = std::move(decoded);
        return true;
    } catch (const std::bad_alloc&) {
        return false;
    }
}

// Text and panel draws often read the same atlas many times. A DxTex can
// also be overwritten in place before the very next draw. Validate the
// complete fetch descriptor and every raw base-level byte on every hit.
// Never retain guest pointers. The title's workers serialize capture.
struct Snapshot {
    U fetch[6]{};
    std::unique_ptr<Byte[]> raw;
    U rawBytes{}, baseAddress{};
    U coldFrame{};
    U exactFrame{}, matches{}, sampledFrame{};
    std::shared_ptr<const render::Texture> decoded;
    std::size_t size() const { return rawBytes + decoded->rgba.size() * sizeof(U); }
};
// The city and its UI can reuse >24 MiB across successive world/post
// passes. A smaller LRU evicts the next atlas just before its next use.
// Allow a full 32 MiB decoded frame plus 8 MiB for texture source bytes.
// Both limits apply to retained cache data, never to the guest's mappings.
// A live venue can cycle through more small textures than a menu. Keep
// the same byte budget and leave room for more descriptors.
constexpr std::size_t cacheEntries = 768;
std::list<Snapshot> cache;

// Keep an allocation-free index into the LRU. Splicing a hit to the
// front preserves list iterators. At most half the slots are occupied.
// The index and frame scratch together use less than the old 32 KiB
// deduplication scratch. A descriptor hit still compares every raw byte.
constexpr std::size_t indexSlots = 2 * cacheEntries;
std::array<std::optional<std::list<Snapshot>::iterator>, indexSlots> descriptors{};
// A compact history of capacity evictions, indexed by the fetch hash.
// A collision can only change LRU priority, never validate a cache hit.
struct Eviction { U frame, address; };
std::array<Eviction, indexSlots> evictions{};
U captureFrame{}, pressureMisses{};
std::size_t firstSlot(const U (&fetch)[6]) {
    U hash = 0;
    for (auto word : fetch) hash = (hash ^ word) * 2654435761u;
    return (std::uint64_t(hash) * indexSlots) >> 32;
}
std::size_t findSlot(const U (&fetch)[6]) {
    auto i = firstSlot(fetch);
    while (descriptors[i] && std::memcmp((*descriptors[i])->fetch, fetch, sizeof(fetch)))
        i = (i + 1) % indexSlots;
    return i;
}
void evict(std::list<Snapshot>::iterator it) {
    // Close this hole in a collision chain. An entry may move back only
    // if its search would have crossed the hole, including on wraparound.
    auto hole = findSlot(it->fetch);
    for (auto i = (hole + 1) % indexSlots; descriptors[i]; i = (i + 1) % indexSlots) {
        const auto home = firstSlot((*descriptors[i])->fetch);
        if ((hole + indexSlots - home) % indexSlots < (i + indexSlots - home) % indexSlots) {
            descriptors[hole] = descriptors[i];
            hole = i;
        }
    }
    descriptors[hole].reset();
    stats.bytes -= it->size();
    cache.erase(it);
}

// TU5 OutfitConfig::MatSwap::Compose tests the no-Z render target bits
// (0x22), fills it in the chosen colour, then draws the clothing layers
// and any patches. The sync GPU never writes those pixels into the guest.
// Retain separately from raw atlases, as the game may draw an outfit
// only once and sample it thousands of frames later.
constexpr U outfitType = 0x22, targetSide = 256, targetEntries = 64;
constexpr U targetLayers = 32;
struct TargetKey {
    U texture{}, width{}, height{}, descriptor{}, base{};
    bool operator==(const TargetKey&) const = default;
};
struct ResolvedTarget {
    TargetKey key;
    std::shared_ptr<const render::Texture> pixels;
};
std::list<ResolvedTarget> targets; // at most 64 * 256 * 256 * 4 = 16 MiB
std::unique_ptr<render::FrameCapture> pending;
TargetKey opened;

// Alpha testing must run before reducing a cutout. Sampling one column of
// a two-column mask would turn thin strands into either a hole or solid
// cloth. Average coverage, weighting RGB by alpha to exclude hidden colors.
void resolveCutout(render::Texture& image) {
    const U pitch = image.width;
    image.width /= 2;
    image.height /= 2;
    std::vector<U> reduced(image.width * image.height);
    for (U y = 0; y < image.height; ++y) for (U x = 0; x < image.width; ++x) {
        const U* p = image.rgba.data() + 2*(y*pitch + x);
        U alpha = 0, r = 0, g = 0, b = 0;
        for (U pixel : {p[0], p[1], p[pitch], p[pitch+1]}) {
            const U a = pixel >> 24;
            alpha += a;
            r += (pixel & 255) * a;
            g += ((pixel >> 8) & 255) * a;
            b += ((pixel >> 16) & 255) * a;
        }
        if (alpha) {
            auto channel = [alpha](U sum) { return (sum + alpha/2)/alpha; };
            reduced[y*image.width+x] = channel(r) | channel(g)<<8 | channel(b)<<16 |
                                       ((alpha+2)/4)<<24;
        }
    }
    image.rgba.swap(reduced);
}

bool readTarget(Arena& memory, U texture, const Byte* tex, TargetKey& key) {
    if (!tex || gf::Be32(tex + 0x48) != outfitType) return false;
    key = {texture, gf::Be32(tex + 0x4c), gf::Be32(tex + 0x50), gf::Be32(tex + 0x78)};
    if (!key.width || !key.height || key.width > maxDimension || key.height > maxDimension)
        return false;
    // As in desktop TexBase, distinguish a new backing at the same DxTex.
    if (key.descriptor) {
        const auto* d3d = object(memory, key.descriptor, 0x24);
        if (!d3d) return false;
        key.base = gf::Be32(d3d + 0x20) & 0xfffff000u;
    }
    return true;
}

// Comparing every texture of every draw in full reads 7 to 17 MiB per frame
// and pushes the game's own data out of the CPU caches. Block-compressed art
// is loaded once and drawn for minutes. After eight frames of exact matches,
// sample it on each draw and repeat the exact comparison every 16 to 23
// frames, spread over the resources. Uncompressed textures, which the title
// may edit in place, and the Animated mode always compare every byte.
bool unchanged(Snapshot& snap, const Byte* now) {
    const U format = snap.fetch[1] & 63, age = captureFrame - snap.exactFrame;
    const bool settled = expandedCaptureCaches && usage.tracked && format >= 18 && format <= 20 &&
                         snap.rawBytes >= 16384 && snap.matches >= 8 &&
                         age < 16 + (snap.baseAddress >> 12) % 8;
    if (settled) {
        // The same art often covers many draws of one picture.
        if (snap.sampledFrame == captureFrame) return true;
        ++stats.sampled;
        if (!CaptureSampleEqual(snap.raw.get(), now, snap.rawBytes, captureFrame)) return false;
        snap.sampledFrame = captureFrame;
        return true;
    }
    stats.comparedBytes += snap.rawBytes;
    if (!CaptureBytesEqual(snap.raw.get(), now, snap.rawBytes)) return false;
    if (age || !snap.matches) ++snap.matches;
    snap.exactFrame = captureFrame;
    return true;
}

bool lookup(Arena& memory, Source& s, std::shared_ptr<const render::Texture>& decoded) {
    const auto found = descriptors[findSlot(s.fetch)];
    if (found) {
        const auto it = *found;
        // The exact six-word descriptor determines the validated layout,
        // even when the guest has updated the pixels under it. Recheck the
        // mapping each time, retaining no guest pointers or leases.
        s.bytes = it->rawBytes;
        s.layout.base_address = it->baseAddress;
        s.layout.width = it->decoded->width;
        s.layout.height = it->decoded->height;
        s.pixels = pixels(memory, it->baseAddress, it->rawBytes);
        if (!s.pixels) return false;
        if (unchanged(*it, s.pixels)) {
            // Repeated glyphs and panels can share even a low-priority
            // decode. Promote it only if it survives to another frame.
            if (it != cache.begin() && (!it->coldFrame || it->coldFrame != captureFrame))
                cache.splice(cache.begin(), cache, it);
            ++stats.hits;
            decoded = it->decoded;
            return true;
        }
        // A dynamic atlas has changed. Its previous draws still own the old
        // pixels, but its old contents should no longer occupy the cache.
        evict(it);
    } else if (!readLayout(memory, s)) return false;
    ++stats.misses;
    return true;
}

void remember(const Source& s, const std::shared_ptr<const render::Texture>& decoded) {
    const std::size_t size = s.bytes + decoded->rgba.size() * sizeof(U);
    // A venue plus its track can exceed 40 MiB by just a few atlases.
    // Cycling the entire LRU in that case would decode them every tick.
    // Fast mode keeps a full frame and the next camera cut.
    const std::size_t cacheBytes=(expandedCaptureCaches?192u:40u)<<20;
    if (size > cacheBytes) return;
    bool cold = false;
    if (cache.size() >= cacheEntries || stats.bytes > cacheBytes - size) {
        // A cyclic scan just over budget repeatedly evicts the very next
        // texture. Insert rapid re-requests at the eviction end, promoting
        // one in eight as for packed meshes. New scenes still fill normally.
        const auto old = evictions[firstSlot(s.fetch)];
        cold = expandedCaptureCaches && usage.tracked && old.frame &&
               captureFrame - old.frame <= 2 && old.address == s.fetch[1] &&
               ++pressureMisses % 8 != 0;
        do {
            const auto& previous = cache.back().fetch;
            evictions[firstSlot(previous)] = {captureFrame, previous[1]};
            evict(std::prev(cache.end()));
        } while (cache.size() >= cacheEntries || stats.bytes > cacheBytes - size);
    }
    try {
        Snapshot snapshot;
        std::memcpy(snapshot.fetch, s.fetch, sizeof(s.fetch));
        snapshot.raw = std::make_unique_for_overwrite<Byte[]>(s.bytes);
        std::memcpy(snapshot.raw.get(), s.pixels, s.bytes);
        snapshot.rawBytes = s.bytes;
        snapshot.baseAddress = s.layout.base_address;
        snapshot.coldFrame = cold ? captureFrame : 0;
        snapshot.decoded = decoded;
        auto it = cache.insert(cold ? cache.end() : cache.begin(), std::move(snapshot));
        descriptors[findSlot(s.fetch)] = it;
        stats.bytes += size;
    } catch (const std::bad_alloc&) {
        // A successful draw does not depend on caching it.
    }
}

} // namespace

void TrackCaptureFrame(const render::FrameCapture& frame) noexcept {
    ++captureFrame;
    usage.tracked = &frame;
    usage.reusable = false;
    usage.overlay = false;
}
void BeginTrackOverlay(const render::FrameCapture& frame) noexcept {
    if (usage.tracked == &frame && frame.post_boundary == frame.draws.size() &&
        frame.proc_cmds == render::kProcWorld) usage.overlay = true;
}
std::uint32_t CaptureSerial() noexcept { return usage.tracked ? captureFrame : 0; }
bool FitsMeshBudget(const render::FrameCapture& frame, std::size_t addedBytes) noexcept {
    if (addedBytes > maxBytes || !usage.measure(frame)) return false;
    return withinBudget(frame, usage.texels*sizeof(U), usage.geometry(frame) + addedBytes, true);
}
bool FitsSharedMeshBudget(const render::FrameCapture& frame, const render::Geometry& g,
                          std::size_t boneBytes) noexcept {
    if (boneBytes > maxBytes || !usage.measure(frame)) return false;
    const auto cost = usage.meshCost(frame, g);
    return cost <= maxBytes - boneBytes && withinBudget(frame, usage.texels*sizeof(U),
                                                       usage.geometry(frame) + cost + boneBytes, true);
}

DiffuseCacheStats GetDiffuseCacheStats() noexcept {
    auto result = stats;
    result.entries = cache.size();
    return result;
}
namespace {
// A menu movie changes 30 times a second at most and is drawn on every
// displayed frame. Keep the last converted pictures with an exact copy of
// their planes, and hand the same texture out while the bytes match. That
// saves the conversion and the upload. Movies alternate between two sets of
// planes, so remember a few.
struct MoviePicture {
    std::array<U, 18> fetch{};
    std::unique_ptr<Byte[]> raw;
    std::size_t bytes = 0;
    std::shared_ptr<const render::Texture> picture;
    std::uint64_t used = 0;
};
std::array<MoviePicture, 4> movies;
std::uint64_t movieClock = 0;

MoviePicture& movieSlot(const std::array<U, 18>& fetch) {
    auto* oldest = &movies[0];
    for (auto& m : movies) {
        if (m.picture && m.fetch == fetch) return m;
        if (m.used < oldest->used) oldest = &m;
    }
    return *oldest;
}
} // namespace

void ClearDiffuseCache() noexcept {
    movies = {};
    expandedCaptureCaches=false;
    captureFrame = pressureMisses = 0;
    evictions.fill({});
    usage.tracked = nullptr;
    usage.reusable = false;
    descriptors.fill(std::nullopt);
    cache.clear();
    targets.clear();
    pending.reset();
    stats = {};
}

void BeginDiffuseTarget(Arena& memory, U texture) noexcept {
    pending.reset();
    if (!texture) return;
    // A new bind invalidates the last version, even if capture fails.
    targets.remove_if([&](const auto& t) { return t.key.texture == texture; });
    if (!readTarget(memory, texture, object(memory, texture, 0x7c), opened)) return;
    try {
        auto frame = std::make_unique<render::FrameCapture>();
        auto& pass = frame->passes.emplace_back();
        pass.tex_obj = texture;
        pass.tex_type = outfitType;
        pass.width = opened.width;
        pass.height = opened.height;
        pass.clear_flags = 0x0f;
        pass.version = 1;
        pending = std::move(frame);
    } catch (const std::bad_alloc&) {}
}
render::FrameCapture* PendingDiffuseTarget() noexcept {
    return pending && pending->draws.size() < targetLayers ? pending.get() : nullptr;
}
bool EndDiffuseTarget(Arena& memory, U texture) noexcept try {
    auto frame = std::move(pending);
    if (!frame || opened.texture != texture || frame->draws.empty()) return false;
    TargetKey current;
    if (!readTarget(memory, texture, object(memory, texture, 0x7c), current) || current != opened)
        return false;
    auto& pass = frame->passes.front();
    pass.draw_count = U(frame->draws.size());
    // Geometry is in clip space. Reduce dimensions only after DrawRect
    // has normalized guest coordinates at the original size.
    while (pass.width > targetSide || pass.height > targetSide) {
        pass.width = std::max(1u, pass.width / 2);
        pass.height = std::max(1u, pass.height / 2);
    }
    // Only mask layers pay for the temporary 2x2 samples, once on compose.
    // Retained targets stay within the original 256-side / 16 MiB limit.
    const bool mask = pass.width < opened.width && pass.height < opened.height &&
        std::any_of(frame->draws.begin(), frame->draws.end(), [](const auto& d) {
            return d.alpha_cut && d.alpha_threshold > 0 && d.tex;
        });
    if (mask) {
        pass.width *= 2;
        pass.height *= 2;
    }
    render::RasterOptions options;
    options.width = options.height = options.msaa = 1; // no visible back buffer here
    options.post = options.gamma = options.lighting = options.filtering = false;
    options.self_shadow = options.normal_maps = false;
    auto image = std::make_shared<render::Texture>();
    render::RasterStats result;
    if (!render::RasterizeTarget(*frame, options, texture, pass.version,
                                 image->rgba, image->width, image->height, &result) ||
        !result.pixels || image->rgba.empty()) return false;
    if (mask) {
        if (image->width != pass.width || image->height != pass.height ||
            image->rgba.size() != pass.width * pass.height) return false;
        resolveCutout(*image);
    }
    image->format = 6;
    targets.push_front({current, std::move(image)});
    if (targets.size() > targetEntries) targets.pop_back();
    ++stats.resolvedTargets;
    return true;
} catch (const std::bad_alloc&) { return false; }

bool AttachDiffuse(Arena& memory, const render::FrameCapture& frame, U texture,
                   render::DrawItem& draw) {
    if (!texture) { draw.tex.reset(); return true; }
    const auto* tex = object(memory, texture, 0x7c);
    if (!tex || frame.draws.size() >= maxDraws) return false;
    const U type = gf::Be32(tex + 0x48);
    if (type == outfitType) {
        TargetKey key;
        if (!readTarget(memory, texture, tex, key)) return false;
        for (auto it = targets.begin(); it != targets.end(); ++it) {
            if (it->key != key) continue;
            if (!fits(frame, it->pixels->rgba.size(), it->pixels.get(), &draw)) break;
            draw.tex = it->pixels;
            targets.splice(targets.begin(), targets, it);
            ++stats.targetHits;
            return true;
        }
    }
    // If no matching pass was captured, use the skinned mesh's own
    // material/vertex colour. Keep alpha-tested hair and UI on their
    // usual path: a solid fill would turn their transparent areas opaque.
    if ((type == outfitType || type == 2) && !draw.bones.empty() && !draw.alpha_cut &&
        !draw.target && draw.blend == 1) {
        draw.tex.reset();
        ++stats.materialFallbacks;
        return true;
    }
    Source source;
    std::shared_ptr<const render::Texture> cached;
    if (!readFetch(memory, tex, source) || !lookup(memory, source, cached)) return false;
    if (!fits(frame, source.texels(), cached.get(), &draw)) return false;
    if (cached) draw.tex = std::move(cached);
    else {
        if (!expand(source, draw)) return false;
        remember(source, draw.tex);
    }
    return true;
}

bool DecodeMoviePlanes(Arena& memory, const render::FrameCapture& frame, U yAddr, U crAddr,
                       U cbAddr, render::DrawItem& item) {
    Source y, cr, cb;
    if (!render::IsMovie(item) || item.target || frame.draws.size() >= maxDraws ||
        !yAddr || !crAddr || !cbAddr || !getSource(memory, object(memory, yAddr, 0x7c), y) ||
        !getSource(memory, object(memory, crAddr, 0x7c), cr) ||
        !getSource(memory, object(memory, cbAddr, 0x7c), cb)) return false;
    if (cr.layout.width != cb.layout.width || cr.layout.height != cb.layout.height ||
        !fits(frame, std::max({y.texels(), cr.texels(), cb.texels()}))) return false;
#if defined(__GNUC__) || defined(__clang__)
    auto bytePlane = [](const Source& plane) {
        return plane.layout.format == 2 && (plane.layout.swizzle & 7) == 0;
    };
    const U width = y.layout.width, height = y.layout.height;
    if (bytePlane(y) && bytePlane(cr) && bytePlane(cb) && width % 8 == 0 &&
        width == 2*cr.layout.width && height == 2*cr.layout.height) {
        const std::array<const Source*, 3> planes{&y, &cr, &cb};
        std::array<U, 18> fetch{};
        std::size_t bytes = 0;
        for (std::size_t i = 0; i < planes.size(); ++i) {
            std::copy(std::begin(planes[i]->fetch), std::end(planes[i]->fetch), fetch.begin() + i*6);
            bytes += planes[i]->bytes;
        }
        auto& last = movieSlot(fetch);
        last.used = ++movieClock;
        if (last.picture && last.fetch == fetch && last.bytes == bytes) {
            bool same = true;
            std::size_t at = 0;
            for (const auto* p : planes) {
                same = same && CaptureBytesEqual(last.raw.get() + at, p->pixels, p->bytes);
                at += p->bytes;
            }
            if (same) {
                item.tex = last.picture;
                item.rect_shader = 6;
                ++stats.movieReuses;
                return true;
            }
        }
        last.picture.reset();
        try {
            // Sample linear rows in place. Tiled input needs only a single
            // byte per sample instead of a full intermediate RGBA texture.
            std::array<std::unique_ptr<Byte[]>,3> scratch;
            auto plane = [&](const Source& src, unsigned i) -> movie_detail::Plane {
                const auto& l = src.layout;
                const auto& p = src.place;
                if (!l.tiled) return {src.pixels+p.offset+p.y_blocks*p.row_bytes+p.x_blocks, p.row_bytes};
                scratch[i] = std::make_unique_for_overwrite<Byte[]>(std::size_t(l.width)*l.height);
                gf::UntileLevel8(src.pixels, l, p, l.width, l.height, scratch[i].get());
                return {scratch[i].get(), l.width};
            };
            auto out = std::make_shared<render::Texture>();
            out->width = width;
            out->height = height;
            out->format = 6;
            out->rgba.resize(std::size_t(width)*height);
            movie_detail::convert420(plane(y,0),plane(cr,1),plane(cb,2),width,height,out->rgba.data());
            if (last.bytes != bytes || !last.raw) {
                last.bytes = 0;
                last.raw = std::make_unique_for_overwrite<Byte[]>(bytes);
                last.bytes = bytes;
            }
            std::size_t at = 0;
            for (const auto* p : planes) {
                std::memcpy(last.raw.get() + at, p->pixels, p->bytes);
                at += p->bytes;
            }
            last.fetch = fetch;
            last.picture = std::move(out);
            item.tex = last.picture;
            item.rect_shader = 6;
            return true;
        } catch (const std::bad_alloc&) {
            return false;
        }
    }
#endif
    render::DrawItem luma{}, red{}, blue{};
    luma.rect_shader = render::kMovieShader;
    if (!expand(y,luma) || !expand(cr,red) || !expand(cb,blue) ||
        !DecodeMovie(luma,*red.tex,*blue.tex)) return false;
    item.tex = std::move(luma.tex);
    item.rect_shader = luma.rect_shader;
    return true;
}

bool CaptureRect(Arena& memory, render::FrameCapture& frame, U rnd, U rect, U mat,
                 std::int32_t shader, U color, U color1, U color2, const render::DrawItem* resolvedMovie) {
    if (frame.draws.size() >= maxDraws) return false;
    const auto* renderer = object(memory, rnd, 0x44);
    const auto* bounds = object(memory, rect, 16);
    const auto* material = mat ? object(memory, mat, 0xa4) : nullptr;
    if (!renderer || !bounds || (mat && !material)) return false;
    const auto* pass = &frame == PendingDiffuseTarget() ? &frame.passes.front() : nullptr;
    const U width = pass ? pass->width : gf::Be32(renderer + 0x3c);
    const U height = pass ? pass->height : gf::Be32(renderer + 0x40);
    if (!width || !height || width > 16384 || height > 16384) return false;
    render::DrawItem item{};
    if (pass) item.target = pass->tex_obj;
    item.rect_shader = shader;
    item.mesh = mat;
    item.prelit = true;
    item.blend = 1;
    for (U i = 0; i < 4; ++i) {
        item.world.m[i][i] = item.view_proj.m[i][i] = 1.f;
        item.color[i] = material ? gf::BeF32(material + 0x2c + i * 4) : 1.f;
        item.rect[i] = gf::BeF32(bounds + i * 4);
        if (!std::isfinite(item.color[i]) || !std::isfinite(item.rect[i]) ||
            std::abs(item.rect[i]) > 1048576.f) return false;
    }
    if (!item.rect[2] || !item.rect[3]) return false;

    float xx = 1, xy = 0, yx = 0, yy = 1, tx = 0, ty = 0;
    if (material) {
        item.blend = static_cast<int>(gf::Be32(material + 0x28));
        item.z_mode = static_cast<int>(gf::Be32(material + 0x3c));
        item.alpha_cut = material[0x9b] != 0;
        item.alpha_threshold = static_cast<int>(gf::Be32(material + 0xa0));
        if (gf::Be32(material + 0x44) == 4) { // kTexGenXfmOrigin
            const auto* xfm = material + 0x4c;
            xx = gf::BeF32(xfm);        xy = gf::BeF32(xfm + 4);
            yx = gf::BeF32(xfm + 0x10); yy = gf::BeF32(xfm + 0x14);
            tx = gf::BeF32(xfm + 0x30); ty = gf::BeF32(xfm + 0x34);
        }
    }
    // Material color overrides both gradient arguments when not prelit.
    // DrawRect prefers its horizontal gradient when both endpoints exist.
    const bool overrideColor = material && !material[0x9a];
    U first, last;
    if (!colorAt(memory, overrideColor ? mat + 0x2c : color, first)) return false;
    std::array<U, 4> rgba{first, first, first, first};
    if (!overrideColor && (color1 || color2)) {
        if (!colorAt(memory, color1 ? color1 : color2, last)) return false;
        rgba[2] = rgba[color1 ? 1 : 3] = last;
    }
    std::array<render::Vertex, 4> corners{};
    for (U k = 0; k < 4; ++k) {
        const float u = k == 1 || k == 2 ? 1.f : 0.f, v = k >= 2 ? 1.f : 0.f;
        auto& vertex = corners[k];
        vertex.pos[0] = (item.rect[0] + u * item.rect[2]) / float(width) * 2.f - 1.f;
        vertex.pos[1] = 1.f - (item.rect[1] + v * item.rect[3]) / float(height) * 2.f;
        vertex.nrm[2] = -1.f;
        vertex.uv[0] = xx * u - yx * v + tx;
        vertex.uv[1] = yy * v - xy * u + ty;
        for (float value : vertex.uv)
            if (!std::isfinite(value) || std::abs(value) > 65536.f) return false;
        vertex.color = rgba[k];
    }
    try {
        if (resolvedMovie && resolvedMovie->tex) item.tex=resolvedMovie->tex;
        else if (material && !AttachDiffuse(memory, frame, gf::Be32(material + 0x94), item))
            return false;
        auto geom = std::make_shared<render::Geometry>();
        geom->verts.assign(corners.begin(), corners.end());
        geom->indices = {0, 1, 2, 0, 2, 3};
        item.geom = std::move(geom);
        frame.draws.push_back(std::move(item));
        if (frame.draws.back().tex) ++frame.textured;
        return true;
    } catch (const std::bad_alloc&) {
        return false;
    }
}
} // namespace band3::nx2
