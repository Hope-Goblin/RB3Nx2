// SPDX-License-Identifier: GPL-2.0-only
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "src/Render/scene_capture.h"

namespace band3::gpu {

// Keep in sync with scene.vert and scene.frag. The guest uses row vectors,
// so GLSL's column-major matrices read the guest's transpose directly.
struct Push {
    render::Mat4 vp;
    float color[4];
    float depth[4];       // DepthMap p, q, r and alpha threshold in [0,255]
    uint32_t params[4];   // matrix base, bone count, flags, packed extent (0 = rect)
};
static_assert(sizeof(Push) == 112 && offsetof(Push, params) == 96);

struct Draw {
    std::shared_ptr<const render::Texture> texture;
    Push push;
    float viewport[4];     // x, y, positive width, positive height
    uint32_t firstIndex, indexCount;
    int32_t vertexOffset;
    uint32_t blend, zMode;
    bool clearDepth;
    bool resident{};
    float scrollSpeed{};
};

// Match the source through the last bone weight. Keep authored normals
// at full precision for the venue. Tangent frames stay in the CPU cache.
struct PackedVertex {
    float pos[3];
    float nrm[3];
    float uv[2];
    uint32_t color;  // RGBA8 UNORM
    uint8_t bone[4]; // RGBA8 UINT
    float weight[4];
};
static_assert(sizeof(PackedVertex) == 56 && offsetof(PackedVertex, pos) == 0 &&
              offsetof(PackedVertex, nrm) == 12 && offsetof(PackedVertex, uv) == 24 &&
              offsetof(PackedVertex, color) == 32 && offsetof(PackedVertex, bone) == 36 &&
              offsetof(PackedVertex, weight) == 40);

// Indices remain local to the original mesh. The storage buffer points to
// the whole matrices array.
struct SceneData {
    std::vector<PackedVertex> vertices;
    std::vector<uint16_t> indices;
    std::vector<render::Mat4> matrices;
    std::vector<Draw> draws;
    unsigned lit{},filtered{};
    // Scratch indices belong to a single PackScene call. They retain
    // capacity across frames without keeping guest meshes alive.
    struct Slot {uint32_t source, drawPlusOne;};
    std::vector<Slot> slots;
    std::vector<uint32_t> seenCameras;
};

// Pack back-buffer draws in [begin, end), preserving capture order. Retains
// output capacity across frames. A valid range may contain no visible draws.
class MeshCache;
struct TrackMotion;
bool PackScene(const render::FrameCapture& frame, size_t begin, size_t end,
               uint32_t width, uint32_t height, SceneData& out, MeshCache* cache=nullptr,
               const TrackMotion* motion=nullptr);

}  // namespace band3::gpu
