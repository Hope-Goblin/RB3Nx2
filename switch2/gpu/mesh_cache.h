// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "scene_data.h"

#include <cstring>
#include <unordered_map>

namespace band3::gpu {
struct MeshSpan {
    uint32_t first, count;
    int32_t base;
    bool resident{};
};

// A world snapshot starts only after the last submission has retired.
// Cached entries are append-only for the entire lifetime of that snapshot,
// so releasing the guest before submission cannot invalidate a draw. HUD
// submissions use their own streaming data and never touch this store.
class MeshCache {
    struct Entry {
        std::weak_ptr<const render::Geometry> owner;
        MeshSpan span;
    };
    std::unordered_map<const render::Geometry*,Entry> entries;
    uint8_t* mapped{};
    size_t size{}, cursor{};
    bool recycle{}, cursorAtStart{};
public:
    bool dirty{};
    uint64_t hits{}, savedBytes{}, uploadedBytes{};

    void begin(uint8_t* memory, size_t capacity) {
        if (recycle || mapped != memory || size != capacity) {
            entries.clear();
            mapped = memory;
            size = capacity;
            cursor = 0;
            recycle = false;
        }
        cursorAtStart=cursor!=0;
    }
    bool lookup(const std::shared_ptr<const render::Geometry>& owner, MeshSpan& span) {
        auto found=entries.find(owner.get());
        if (found==entries.end()) return false;
        // Packed guest data is byte-validated before sharing its immutable
        // Geometry. A reused address alone must never resurrect stale vertices.
        const auto& key=found->second.owner;
        if (key.expired() || key.owner_before(owner) || owner.owner_before(key)) return false;
        span=found->second.span;
        ++hits;
        savedBytes+=owner->verts.size()*sizeof(PackedVertex)+span.count*sizeof(uint16_t);
        return true;
    }
    // Cache substantial geometry retained by the source cache. Keep small
    // labels, particles, and one-shot geometry on the existing stream.
    bool reserve(const std::shared_ptr<const render::Geometry>& owner, MeshSpan& span) {
        constexpr size_t stride=sizeof(PackedVertex);
        const size_t vb=owner->verts.size()*stride, ib=sizeof(uint16_t)*span.count;
        if (!mapped || owner.use_count()<2 || vb+ib<4096 || vb+ib>size) return false;
        const size_t firstVertex=(cursor+stride-1)/stride;
        const size_t start=firstVertex*stride;
        if (start+vb+ib>size) {
            // Fall back to the transient stream on overflow. Never recycle
            // a span referenced by an earlier draw in the current snapshot.
            if (cursorAtStart) recycle=true;
            return false;
        }
        span.base=int32_t(firstVertex);
        span.first=uint32_t((start+vb)/sizeof(uint16_t));
        span.resident=true;
        entries.insert_or_assign(owner.get(),Entry{owner,span});
        cursor=start+vb+ib;
        uploadedBytes+=vb+ib;
        dirty=true;
        return true;
    }
    uint8_t* vertices(MeshSpan span) { return mapped+size_t(span.base)*sizeof(PackedVertex); }
    void indices(MeshSpan span, const uint16_t* src) {
        std::memcpy(mapped+size_t(span.first)*sizeof(uint16_t),src,span.count*sizeof(uint16_t));
    }
};
} // namespace band3::gpu
