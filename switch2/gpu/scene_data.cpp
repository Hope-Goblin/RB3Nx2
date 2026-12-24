// SPDX-License-Identifier: GPL-2.0-only
#include "gpu/scene_data.h"
#include "gpu/mesh_cache.h"
#include "gpu/track_motion.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <utility>

#include "src/Render/shade_model.h"
#include "src/Render/soft_raster.h"

namespace band3::gpu {
namespace {

enum : uint32_t {
    kPrelit = 1, kTextured = 2, kCullCW = 4, kCullCCW = 8, kAlphaCut = 16, kTexGen = 32,
    kLit = 64, kAO = 128, kBox = 256, kPointShift = 9, kSpec = 2048, kRim = 4096,
    kSkin = 8192, kHair = 16384, kLinear = 32768, kAddressShift = 16
};

using Span = MeshSpan;

// Copy each distinct mesh once. The guest reuses meshes for multiple actors,
// materials and transforms, and keeps their index buffers relative to zero.
bool AppendMesh(const std::shared_ptr<const render::Geometry>& geometry, SceneData& scene,
                Span& span, size_t& used, MeshCache* cache) {
    if (cache && cache->lookup(geometry,span)) return true;
    const auto& g = *geometry;
    if (g.verts.size() > size_t(INT32_MAX) - used ||
        g.indices.size() > size_t(UINT32_MAX) - scene.indices.size()) return false;
    const size_t count = g.indices.size() - g.indices.size() % 3;
    const auto end = g.indices.begin() + count;
    // Out-of-range indices could otherwise fetch a different mesh's vertices.
    if (g.verts.size() <= UINT16_MAX) {
        // Only the largest value matters. This reduction can be vectorized.
        uint16_t high = 0;
        for (size_t i = 0; i < count; ++i) high = std::max(high, g.indices[i]);
        if (high >= g.verts.size()) return false;
    }
    span = {uint32_t(scene.indices.size()), uint32_t(count), int32_t(used)};
    // Reuse initialized slots from the last frame to avoid clearing the
    // entire vertex buffer just before overwriting it.
    uint8_t* dst;
    if (cache && cache->reserve(geometry,span)) {
        dst=cache->vertices(span);
    } else {
        const size_t endVertex = used + g.verts.size();
        if (endVertex > scene.vertices.size()) scene.vertices.resize(endVertex);
        dst = reinterpret_cast<uint8_t*>(scene.vertices.data() + used);
        used = endVertex;
    }
    // One contiguous copy preserves the original float and byte values.
    constexpr size_t srcUv = offsetof(render::Vertex, uv);
    constexpr size_t dstUv = offsetof(PackedVertex, uv);
    constexpr size_t tail = sizeof(PackedVertex) - dstUv;
    static_assert(offsetof(render::Vertex, color) - srcUv == offsetof(PackedVertex, color) - dstUv);
    static_assert(offsetof(render::Vertex, bone) - srcUv == offsetof(PackedVertex, bone) - dstUv);
    static_assert(offsetof(render::Vertex, weight) - srcUv == offsetof(PackedVertex, weight) - dstUv);
    static_assert(offsetof(render::Vertex, tan) - srcUv == tail);
    static_assert(srcUv == dstUv && offsetof(render::Vertex,nrm)==offsetof(PackedVertex,nrm));
    for (const auto& v : g.verts) {
        std::memcpy(dst, &v, sizeof(PackedVertex));
        dst += sizeof(PackedVertex);
    }
    if (span.resident) cache->indices(span, g.indices.data());
    else scene.indices.insert(scene.indices.end(), g.indices.begin(), end);
    return true;
}

uint32_t PackExtent(float w, float h) {
    const auto pixels = [](float n) { return uint32_t(std::clamp(n + 0.5f, 1.f, 65535.f)); };
    return pixels(w) | (pixels(h) << 16);
}

void Material(const render::FrameCapture& frame, const render::DrawItem& item,
              const render::RasterOptions& opts, SceneData& scene, Draw& draw) {
    using namespace render::shade;
    const auto& tex = item.tex;
    if (tex && render::SamplesDiffuse(item) && tex->width && tex->height &&
        uint64_t(tex->width) * tex->height <= tex->rgba.size()) draw.texture = tex;

    // Share the game's material constants with soft_raster.
    // Particles use prelit color, DrawRect uses vertex color and a white tint.
    ShadeParams sp;
    const auto* shade=ShadeOf(frame,item);
    PackShade(item, shade, opts, bool(draw.texture), sp);
    const uint32_t f = sp.flags.x;
    const float intensity = (f & kShadeIntensify) ? sp.emissive.y : 1.0f;
    auto& push = draw.push;
    push.color[0] = sp.color.x * intensity;
    push.color[1] = sp.color.y * intensity;
    push.color[2] = sp.color.z * intensity;
    push.color[3] = sp.color.w * intensity;
    push.depth[3] = sp.alpha_cut.x;
    uint32_t flags = 0;
    if (f & kShadePrelit) flags |= kPrelit;
    if (f & kShadeTextured) flags |= kTextured;
    if (f & kShadeAlphaCut) flags |= kAlphaCut;
    if (render::Culls(item.cull, true)) flags |= kCullCW;
    if (render::Culls(item.cull, false)) flags |= kCullCCW;

    push.params[0] = uint32_t(scene.matrices.size());
    push.params[1] = uint32_t(item.bones.size());
    if (!item.bones.empty()) {
        scene.matrices.insert(scene.matrices.end(), item.bones.begin(), item.bones.end());
    } else {
        auto& world = scene.matrices.emplace_back(item.world);
        if (f & kShadeBillboard) {
            // Billboard() uses the card's XZ plane. Only its world-space
            // translation and squash scale survive the camera-facing rotation.
            const int order[] = {0, 2, 1};
            for (int row = 0; row < 3; ++row) {
                const auto& v = sp.billboard[order[row]];
                world.m[row][0] = v.x * world.m[3][3];
                world.m[row][1] = v.y * world.m[3][3];
                world.m[row][2] = v.z * world.m[3][3];
            }
        }
    }
    const auto& u = sp.texgen[0];
    const auto& v = sp.texgen[1];
    if ((flags & kTextured) &&
        (u.x != 1 || u.y != 0 || u.w != 0 || v.x != 0 || v.y != 1 || v.w != 0)) {
        // An optional texture transform follows this draw's matrix palette.
        render::Mat4 uv{};
        uv.m[0][0] = u.x; uv.m[1][0] = u.y; uv.m[3][0] = u.w;
        uv.m[0][1] = v.x; uv.m[1][1] = v.y; uv.m[3][1] = v.w;
        scene.matrices.push_back(uv);
        flags |= kTexGen;
    }
    if ((f & kShadeLit) && item.rect_shader<0) {
        // Four matrices' worth of stage data follow the model and optional
        // UV matrices. GLSL reads the rows as consecutive vec4 columns.
        render::Mat4 extra[4]{};
        auto row=[&](unsigned i,const float4& value){
            std::memcpy(extra[i/4].m[i%4],&value,sizeof(value));
        };
        row(0,sp.ambient);row(1,sp.eye);row(2,sp.specular);row(3,sp.rim);
        row(4,sp.point_pos[0]);row(5,sp.point_pos[1]);
        row(6,sp.point_color[0]);row(7,sp.point_color[1]);
        for(unsigned i=0;i<6;++i)row(8+i,sp.box[i]);
        row(14,sp.ao);
        scene.matrices.insert(scene.matrices.end(),extra,extra+4);
        flags|=kLit | (std::min(sp.flags.y,2u)<<kPointShift);
        if(f&kShadeAO)flags|=kAO;
        if(f&kShadeBox)flags|=kBox;
        if(f&kShadeSpecular)flags|=kSpec;
        if(f&kShadeRim)flags|=kRim;
        if(f&kShadeSkin)flags|=kSkin;
        if(f&kShadeHair)flags|=kHair;
        ++scene.lit;
    }
    // Filter moving perspective surfaces without softening 2D glyphs.
    if(draw.texture && item.rect_shader<0 && draw.texture->width>4 && draw.texture->height>4 &&
       (shade || std::abs(item.view_proj.m[0][3])+std::abs(item.view_proj.m[1][3])+
                    std::abs(item.view_proj.m[2][3])>1e-5f)){
        flags|=kLinear;
        ++scene.filtered;
    }
    if(draw.texture && shade && shade->diffuse_sampler.filtered){
        const auto& sampler=shade->diffuse_sampler;
        const auto mode=sampler.clamp_x;
        if(mode==sampler.clamp_y && (mode==1 || mode==2 || (mode==6 && !sampler.border_white)))
            flags|=uint32_t(mode)<<kAddressShift;
    }
    push.params[2] = flags;
    push.params[3] = item.rect_shader >= 0 ? 0 : PackExtent(draw.viewport[2], draw.viewport[3]);
}

}  // namespace

bool PackScene(const render::FrameCapture& frame, size_t begin, size_t end,
               uint32_t width, uint32_t height, SceneData& out, MeshCache* cache,
               const TrackMotion* motion) {
    out.draws.clear();
    out.lit=out.filtered=0;
    size_t used = 0;
    out.indices.clear();
    out.matrices.clear();
    end = std::min(end, frame.draws.size());
    if (!width || !height || begin >= end) {
        out.vertices.clear();
        return width && height && begin == end;
    }

    // Avoid a node allocation per mesh and camera on every pass. At most
    // one insertion per source draw and at most 50% occupancy guarantee
    // a vacant slot. Resolve collisions against the live input identity.
    const auto n=end-begin;
    if(n>UINT32_MAX)return false;
    const auto capacity=std::bit_ceil(std::max<size_t>(8,2*n));
    if(out.slots.size()<capacity)out.slots.resize(capacity);
    std::fill_n(out.slots.begin(),capacity,SceneData::Slot{});
    auto& cameras=out.seenCameras;
    cameras.clear();
    out.draws.reserve(end - begin);
    out.matrices.reserve(end - begin);
    const auto layout = render::LayoutBackBuffer(frame);
    render::RasterOptions opts;
    opts.width = width;
    opts.height = height;
    opts.lighting = true;
    opts.texture_passes = opts.post = opts.gamma = false;

    bool clear = false;
    uint32_t lastCamera = 0;
    for (size_t i = begin; i < end; ++i) {
        const auto& item = frame.draws[i];
        if (layout.cameras && i == frame.post_boundary) clear = true;
        if (!render::DrawnToBackBuffer(item)) continue;
        if (!layout.cameras && item.rect_shader < 0 && item.cam != lastCamera) {
            lastCamera = item.cam;
            if (std::find(cameras.begin(),cameras.end(),item.cam)==cameras.end()) {
                cameras.push_back(item.cam);
                clear=true;
            }
        }
        if (!item.geom || item.geom->verts.empty() || item.geom->indices.size() < 3) continue;
        Draw draw{};
        render::DepthMap depth;
        render::PlaceBackBufferDraw(layout, frame, item, width, height, draw.viewport, depth);
        if (!std::all_of(draw.viewport, draw.viewport + 4, [](float v) { return std::isfinite(v); }) ||
            draw.viewport[2] <= 0 || draw.viewport[3] <= 0) continue;
        const auto id=uint64_t(reinterpret_cast<uintptr_t>(item.geom.get()));
        auto index=((id*0x9e3779b97f4a7c15ULL)>>32)&(capacity-1);
        while(out.slots[index].drawPlusOne &&
              frame.draws[begin+out.slots[index].source].geom.get()!=item.geom.get())
            index=(index+1)&(capacity-1);
        auto& entry=out.slots[index];
        Span mesh{};
        if(!entry.drawPlusOne){
            if(!AppendMesh(item.geom,out,mesh,used,cache))return false;
            entry={uint32_t(i-begin),uint32_t(out.draws.size()+1)};
        }else{
            const auto& prior=out.draws[entry.drawPlusOne-1];
            mesh={prior.firstIndex,prior.indexCount,prior.vertexOffset,prior.resident};
        }
        draw.vertexOffset = mesh.base;
        draw.resident = mesh.resident;
        draw.firstIndex = mesh.first;
        draw.indexCount = mesh.count;
        draw.clearDepth = clear && !out.draws.empty();
        clear = false;
        draw.blend = unsigned(item.blend) <= 7 ? uint32_t(item.blend) : 1;
        draw.zMode = unsigned(item.z_mode) <= 4 ? uint32_t(item.z_mode) : 1;
        draw.push.vp = item.view_proj;
        if (motion && item.rect_shader < 0 && std::isfinite(motion->sourceSeconds) &&
            std::abs(motion->sourceSeconds) <= 0.18f) {
            draw.scrollSpeed = motion->speedAt(i, item.cam);
            // Rebase a one-tick-old capture to the confirmed song clock
            // before applying any bounded, per-display motion correction.
            if (draw.scrollSpeed > 0 && motion->sourceSeconds != 0)
                for (int j = 0; j < 4; ++j)
                    draw.push.vp.m[3][j] -= draw.scrollSpeed * motion->sourceSeconds * draw.push.vp.m[1][j];
        }
        draw.push.depth[0] = depth.p;
        draw.push.depth[1] = depth.q;
        draw.push.depth[2] = depth.r;
        // Matrix indices are uint32_t, with one extra slot for texture transforms.
        if (uint64_t(out.matrices.size()) + item.bones.size() + 6 > UINT32_MAX) return false;
        Material(frame, item, opts, out, draw);
        out.draws.push_back(std::move(draw));
    }
    out.vertices.resize(used);
    return true;
}

}  // namespace band3::gpu
