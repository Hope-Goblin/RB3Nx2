// SPDX-License-Identifier: GPL-2.0-only
// Standalone Vulkan test. Link both gpu/*.cpp sources, the Render objects
// and a Vulkan loader. No window, recorded frames or guest runtime needed.
#include "gpu/mesh_cache.h"
#include "gpu/track_motion.h"
#include "gpu/vulkan.h"
#include "src/Render/scene_capture.h"
#include <array>
#include <cmath>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <memory>
#include <vector>

namespace {
using namespace band3::render;
using Pixels = std::vector<uint32_t>;
constexpr int width = 640, height = 360;
constexpr uint32_t red = 0xff0000ff, green = 0xff00ff00, blue = 0xffff0000;
constexpr uint32_t white = 0xffffffff, clear = 0xff332211, fallback = 0xff634221;

void require(bool ok, const char* what) {
    if (!ok) {
        std::fprintf(stderr, "Failed %s\n", what);
        std::exit(EXIT_FAILURE);
    }
}

// Check RGB well inside each triangle. One UNORM rounding step is allowed.
void expect(const Pixels& pixels, int x, int y, uint32_t expected, const char* what) {
    // Test inputs and sample locations use the original 640 x 360 coordinates.
    require(pixels.size() == 4 * width * height, "720p readback extent");
    const uint32_t actual = pixels[(2 * y) * (2 * width) + 2 * x];
    for (int s : {0, 8, 16}) {
        if (std::abs(int((actual >> s) & 255) - int((expected >> s) & 255)) > 1) {
            std::fprintf(stderr, "%s at (%d,%d) expected %08x, got %08x\n",
                         what, x, y, expected, actual);
            std::exit(EXIT_FAILURE);
        }
    }
}

Mat4 translate(float x, float y) {
    Mat4 m{};
    for (int k = 0; k < 4; ++k) m.m[k][k] = 1;
    m.m[3][0] = x;
    m.m[3][1] = y;
    return m;
}

// Centre in framebuffer pixels. Each quad covers 80 x 72 pixels.
DrawItem& quad(FrameCapture& frame, int x, int y, uint32_t rgba) {
    auto mesh = std::make_shared<Geometry>();
    mesh->verts.resize(4);
    for (int i = 0; i < 4; ++i) {
        auto& v = mesh->verts[i];
        v.uv[0] = i >= 2 ? 1.f : 0.f;
        v.uv[1] = i == 1 || i == 2 ? 1.f : 0.f;
        v.pos[0] = (v.uv[0] - 0.5f) * 0.25f;
        v.pos[1] = (0.5f - v.uv[1]) * 0.4f;
        v.color = white;
    }
    mesh->indices = {0, 1, 2, 0, 2, 3}; // counterclockwise in screen space
    auto& d = frame.draws.emplace_back();
    d.world = translate(2.f * x / width - 1, 1 - 2.f * y / height);
    d.view_proj = translate(0, 0);
    d.geom = mesh;
    d.prelit = true;
    d.blend = 1;
    for (int i = 0; i < 4; ++i) d.color[i] = float((rgba >> (8 * i)) & 255) / 255;
    return d;
}

void testMeshCache() {
    using namespace band3::gpu;
    constexpr size_t verts = 100; // Just over the 4 KiB admission threshold.
    constexpr size_t bytes = verts * sizeof(PackedVertex) + 3 * sizeof(uint16_t);
    constexpr size_t twoMeshes = 2 * bytes + sizeof(PackedVertex);
    std::array<uint8_t, 2 * twoMeshes> memory{};
    MeshCache cache;
    SceneData data;
    FrameCapture f{};
    auto mesh = [](float x) {
        Geometry g{};
        g.verts.resize(verts);
        g.verts[0].pos[0] = x;
        g.indices = {0, 1, verts - 1};
        return g;
    };
    auto append = [&](const std::shared_ptr<const Geometry>& g) {
        auto& draw = f.draws.emplace_back();
        draw.geom = g;
        draw.world = draw.view_proj = translate(0, 0);
        draw.blend = 1;
    };
    auto pack = [&](size_t capacity) {
        cache.begin(memory.data(), capacity);
        return PackScene(f, 0, f.draws.size(), 1280, 720, data, &cache);
    };
    const auto& draws = data.draws;
    auto a = std::make_shared<const Geometry>(mesh(1));
    auto b = std::make_shared<const Geometry>(mesh(2));
    auto c = std::make_shared<const Geometry>(mesh(3));
    append(a);
    append(b);
    append(a);
    require(pack(twoMeshes) && draws.size() == 3 && data.vertices.empty() && data.indices.empty() &&
            draws[0].resident && draws[1].resident && draws[2].resident &&
            draws[0].firstIndex == draws[2].firstIndex && draws[0].firstIndex != draws[1].firstIndex &&
            cache.uploadedBytes == 2 * bytes, "distinct meshes uploaded once");
    const auto saved = memory;
    cache.dirty = false;
    f.draws[1].world = translate(7, 0);
    require(pack(twoMeshes) && cache.hits == 2 && !cache.dirty && data.matrices[1].m[3][0] == 7,
            "resident mesh retains live transforms");
    append(c);
    require(pack(twoMeshes) && draws[0].resident && draws[1].resident && !draws[3].resident &&
            data.vertices.size() == verts && data.indices.size() == 3 && memory == saved,
            "overflow streams without overwriting current draws");
    f.draws.clear();
    append(c);
    require(pack(twoMeshes) && draws[0].resident && data.vertices.empty() && memory != saved,
            "full cache recycled on the next world");
    f.draws.clear();
    append(std::make_shared<const Geometry>(mesh(9)));
    require(pack(twoMeshes) && !draws[0].resident && data.vertices[0].pos[0] == 9,
            "single-use mesh streams");
    auto bad = std::make_shared<Geometry>(mesh(5));
    bad->indices[1] = verts;
    f.draws.clear();
    append(bad);
    require(!pack(twoMeshes), "invalid geometry rejected before admission");

    // Use a stable address with independent control blocks. Allow enough space
    // for all three uploads so an eviction cannot hide a stale cache hit.
    auto local = mesh(7);
    auto share = [&] { return std::shared_ptr<const Geometry>(&local, [](auto*) {}); };
    const auto before = cache.hits;
    f.draws.clear();
    auto owner = share();
    append(owner);
    require(pack(memory.size()) && draws[0].resident, "first owner admitted");
    auto other = share();
    f.draws.clear();
    append(other);
    require(pack(memory.size()) && draws[0].resident && cache.hits == before,
            "live owners at the same address are distinct");
    owner.reset();
    other.reset();
    f.draws.clear();
    local = mesh(42);
    auto replacement = share();
    append(replacement);
    require(pack(memory.size()) && draws[0].resident && cache.hits == before,
            "expired owner cannot resurrect stale vertices");
    float x;
    std::memcpy(&x, memory.data() + draws[0].vertexOffset * sizeof(PackedVertex), sizeof(x));
    require(x == 42, "replacement vertex bytes");
    std::puts("PASS resident mesh reuse, live transforms, safe eviction and owner identity");
}

FrameCapture world() {
    FrameCapture f{};
    f.game_frame = f.proc_cmds = 1;
    f.has_clear_color = true;
    for (int i = 0; i < 4; ++i) f.clear_color[i] = float((clear >> (8 * i)) & 255) / 255;
    quad(f, 80, 70, red).cull = kCullBack;
    quad(f, 200, 70, green).cull = kCullBack | kCullFrontIsCw;
    auto& tex = quad(f, 320, 70, white);
    auto checker = std::make_shared<Texture>();
    checker->width = checker->height = 2;
    checker->rgba = {red, green, blue, 0x00ffffff};
    tex.tex = checker;
    tex.alpha_cut = true;
    tex.alpha_threshold = 128;
    auto& moved = quad(f, 440, 70, blue);
    moved.view_proj = translate(0.375f, 0); // project 120 pixels to the right
    quad(f, 80, 180, green).z_mode = 1;
    quad(f, 80, 180, blue).z_mode = 1; // equal depth fails the strict test
    quad(f, 320, 180, blue);
    auto& skinned = quad(f, 200, 180, white);
    auto skin = std::make_shared<Geometry>(*skinned.geom);
    for (auto& v : skin->verts) {
        v.bone[1] = 1;
        v.weight[0] = 0.25f;
        v.weight[1] = 0.75f;
        v.color = 0xff2090d0;
    }
    skinned.geom = skin;
    skinned.bones = {translate(0, 0), translate(1, 0)};
    f.post_boundary = uint32_t(f.draws.size());
    f.passes.emplace_back().draw_count = f.post_boundary;
    return f;
}

void testStageLight(band3::gpu::Renderer& renderer,const Pixels& background) {
    FrameCapture stage{},hud{};
    stage.game_frame=stage.proc_cmds=1;
    hud.game_frame=2;hud.post_boundary=0;
    auto state=std::make_shared<ShadeState>();
    state->shader_type=18;
    state->options=(1ull<<shader_opt::kApproxLights)|(1ull<<shader_opt::kRealLights)|
                   (1ull<<shader_opt::kNumPoint);
    for(auto& c:state->ps[ShadeRegIndex(0)])c=1;
    auto& ambient=state->ps[ShadeRegIndex(1)];
    ambient[0]=ambient[1]=ambient[2]=0.5f;ambient[3]=1;
    state->ps[ShadeRegIndex(84)][0]=0.25f;
    state->ps[ShadeRegIndex(84)][2]=0.5f;
    state->ps[ShadeRegIndex(64)][2]=100;
    state->ps[ShadeRegIndex(67)][1]=0.25f;
    state->ps[ShadeRegIndex(67)][3]=1;
    state->vs[ShadeRegIndex(20)][0]=state->vs[ShadeRegIndex(21)][1]=1;
    stage.shades.push_back(state);
    auto& back=quad(stage,320,180,white);
    auto mesh=std::make_shared<Geometry>(*back.geom);
    for(auto& v:mesh->verts)v.nrm[2]=1;
    back.geom=mesh;back.shade=0;back.prelit=false;back.z_mode=1;
    back.world.m[0][0]=back.world.m[1][1]=3;
    auto& front=quad(stage,320,180,red);
    front.z_mode=1;front.view_proj.m[3][3]=0.95f;
    auto& skin=quad(stage,100,180,white);
    auto weighted=std::make_shared<Geometry>(*mesh);
    for(auto& v:weighted->verts){v.bone[0]=1;v.weight[0]=1;}
    skin.geom=weighted;skin.shade=0;skin.prelit=false;
    skin.bones={translate(0,0),skin.world};
    skin.bones[1].m[2][2]=-1;
    auto& bright=quad(stage,100,60,white);
    bright.geom=weighted;bright.shade=0;bright.prelit=false;
    bright.bones={translate(0,0),bright.world};
    auto& cloth=quad(stage,520,180,white);
    auto pattern=std::make_shared<Texture>();
    pattern->width=pattern->height=8;
    for(int i=0;i<64;++i)pattern->rgba.push_back(i%8<4?red:blue);
    cloth.tex=pattern;cloth.view_proj.m[2][3]=.001f;
    // All five draws use the same atlas in one command buffer. The two
    // halves differ, so leaking between wraps is immediately visible.
    auto edge=[&](int x, int mode, float u){
        auto& d=quad(stage,x,290,white);
        auto flat=std::make_shared<Geometry>(*d.geom);
        for(auto& v:flat->verts)v.uv[0]=u;
        d.geom=flat;d.tex=pattern;d.prelit=false;
        auto material=std::make_shared<ShadeState>();
        material->shader_type=18;
        material->options=1ull<<shader_opt::kDiffuseMap;
        material->diffuse_sampler.filtered=1;
        material->diffuse_sampler.clamp_x=material->diffuse_sampler.clamp_y=uint8_t(mode);
        for(float& c:material->ps[ShadeRegIndex(0)])c=1;
        material->vs[ShadeRegIndex(20)][0]=material->vs[ShadeRegIndex(21)][1]=1;
        d.shade=int(stage.shades.size());stage.shades.push_back(material);
    };
    edge(80,0,-.75f);edge(190,1,-.75f);edge(300,2,1.f);edge(410,6,1.f);edge(520,6,-.75f);
    stage.post_boundary=uint32_t(stage.draws.size());
    stage.passes.emplace_back().draw_count=stage.post_boundary;
    Pixels result;
    require(renderer.world(stage) && renderer.overlay(hud,background,result),"lit stage");
    expect(result,320,180,red,"near unlit surface");
    expect(result,390,180,0xffffbfbf,"ambient, point and box lighting");
    expect(result,100,180,0xff808080,"skinned normal follows bone");
    expect(result,100,60,0xffe8aeae,"skinned highlight preserves the light colour");
    expect(result,80,290,red,"wrap sampler");
    expect(result,190,290,blue,"mirrored repeat sampler");
    expect(result,300,290,blue,"edge clamp at final texel");
    expect(result,410,290,0xff800000,"linear border at final texel");
    expect(result,520,290,0xff000000,"outside transparent border");
    auto read=[&](int x){return result[360*1280+2*x];};
    auto mixed=read(520);
    require((mixed&255)>100 && (mixed&255)<150 && ((mixed>>16)&255)>100,"perspective bilinear filter");
    unsigned minBlue=255;
    for(int x=363;x<=367;++x)minBlue=std::min(minBlue,(read(x)>>16)&255);
    require(minBlue<240 && minBlue>150,"localized contact shading");
    auto retained=result;
    require(renderer.overlay(hud,background,result) && result==retained,"contact darkened twice");
    quad(hud,363,180,white);
    hud.passes.emplace_back().draw_count=1;
    require(renderer.overlay(hud,background,result),"overlay on shaded background");
    expect(result,363,180,white,"occlusion leaked into HUD");
    renderer.resetWorld();
    std::puts("PASS ambient, point lights, skinned normals, bilinear sampling, contact and HUD isolation");
    std::puts("PASS wrap, mirror, edge clamp and transparent border on a shared texture");
}

void testTrackMotion(band3::gpu::Renderer& renderer, const Pixels& background) {
    constexpr uint32_t camera = 0x1234;
    auto venue = world();
    venue.draws[2].cam = camera;
    FrameCapture hud{};
    hud.game_frame = 2;
    quad(hud, 80, 70, green).cam = camera;
    hud.post_boundary = 1;
    quad(hud, 95, 290, red).cam = camera;
    auto& note = quad(hud, 320, 180, white);
    note.cam = camera;
    // One unit along -Y projects 160 pixels right and 90 pixels down.
    note.view_proj.m[1][0] = -0.5f;
    note.view_proj.m[1][1] = 0.5f;
    quad(hud, 590, 290, green).cam = camera + 1;
    quad(hud, 230, 290, blue).cam = camera;
    hud.passes.emplace_back().draw_count = uint32_t(hud.draws.size());
    band3::gpu::TrackMotion motion{};
    motion.songMs = 1000;
    motion.add(2, 4, camera, 20.f);
    motion.correctionSeconds = 0.025f;

    Pixels result;
    auto checkFixed = [&] {
        expect(result, 75, 70, red, "pre-boundary HUD excluded");
        expect(result, 300, 52, red, "fixed world on track camera");
        expect(result, 90, 290, red, "fixed cue before scrolling range");
        expect(result, 585, 290, green, "different camera inside scrolling range");
        expect(result, 225, 290, blue, "fixed cue after scrolling range");
    };
    renderer.resetWorld();
    require(renderer.world(venue), "track venue");
    require(renderer.overlay(hud, background, result, false, false, &motion), "track overlay");
    checkFixed();
    expect(result, 395, 225, white, "initial track correction");
    expect(result, 315, 180, blue, "uncovered venue");
    const auto initial = result;
    require(!renderer.redrawTrack(0.061f) && !renderer.redrawTrack(-0.061f) &&
            !renderer.redrawTrack(std::numeric_limits<float>::quiet_NaN()),
            "unsafe track offset accepted");
    require(renderer.redrawTrack(0.050f, &result), "forward track redraw");
    checkFixed();
    expect(result, 475, 270, white, "absolute forward position");
    expect(result, 395, 225, clear, "no trail behind note");
    require(renderer.redrawTrack(-0.050f, &result), "reverse track redraw");
    checkFixed();
    expect(result, 155, 90, white, "absolute reverse position");
    require(renderer.redrawTrack(0.f, &result), "captured pose redraw");
    expect(result, 315, 180, white, "original note position");
    require(renderer.redrawTrack(0.025f, &result) && result == initial, "cumulative track drift");

    motion.sourceSeconds = 0.025f;
    motion.correctionSeconds = 0;
    require(renderer.overlay(hud, background, result, false, false, &motion) && result == initial,
            "rebased view mismatch");
    require(renderer.redrawTrack(-0.025f, &result), "rebased reverse redraw");
    expect(result, 315, 180, white, "rebased redraw omitted source age");
    checkFixed();
    motion.sourceSeconds = 0;
    motion.correctionSeconds = 0.025f;

    require(renderer.overlay(hud, background, result), "stationary replacement overlay");
    expect(result, 315, 180, white, "replacement inherited track correction");
    require(!renderer.redrawTrack(0.025f), "replacement retained stale track");
    Pixels discard;
    require(renderer.overlay(hud, background, discard, true, false, &motion) && discard.empty(),
            "queued track overlay without readback");
    require(renderer.redrawTrack(0.060f) && renderer.redrawTrack(-0.060f), "queued track redraws");
    require(renderer.redrawTrack(0.025f, &result) && result == initial, "queued track drift");
    renderer.resetWorld();
    require(!renderer.redrawTrack(0.025f) && renderer.active(), "reset retained stale track");
    std::puts("PASS projected track motion, fixed cues, absolute redraws and invalidation");
}
} // namespace

int main() {
    testMeshCache();
    band3::gpu::Renderer renderer;
    require(renderer.start([](const char* line) { std::puts(line); }, [] {}), "Vulkan startup");
    require(renderer.active(), "GPU path inactive");
    Pixels background(width * height, fallback), result;
    FrameCapture hud{};
    hud.game_frame = 2;
    // Pre-boundary draws must never cover the retained picture.
    quad(hud, 80, 70, green);
    hud.post_boundary = 1;
    quad(hud, 320, 180, 0x800000ff).blend = 3;
    quad(hud, 80, 290, white);
    hud.passes.emplace_back().draw_count = uint32_t(hud.draws.size());
    auto draw = [&] { require(renderer.overlay(hud, background, result), "Vulkan overlay"); };
    draw();
    expect(result, 75, 70, fallback, "uploaded background");
    expect(result, 75, 290, white, "foreground geometry");
    const auto uploaded = result;
    require(renderer.overlay(hud, background, result, false, true), "menu upload");
    require(result == uploaded, "menu upload modified overlay");
    Pixels changed(width * height, blue);
    require(renderer.overlay(hud, changed, result, false, true), "retained menu");
    require(result == uploaded, "frozen menu was re-uploaded");
    renderer.resetWorld();
    require(renderer.overlay(hud, changed, result, false, true), "replacement menu");
    expect(result, 75, 70, blue, "stale background after leaving menu");
    renderer.resetWorld();

    // Queue a temporary. Its geometry, transforms and sampled pixels must
    // still be valid when the later overlay call consumes the world.
    require(renderer.world(world()), "Vulkan world");
    draw();
    expect(result, 75, 70, red, "front face and post boundary");
    expect(result, 195, 70, clear, "reversed winding");
    expect(result, 300, 52, red, "top-left texel");
    expect(result, 340, 52, green, "top-right texel");
    expect(result, 300, 88, blue, "bottom-left texel");
    expect(result, 340, 88, clear, "alpha rejection");
    expect(result, 435, 70, clear, "unprojected position");
    expect(result, 555, 70, blue, "view projection");
    expect(result, 75, 180, green, "depth comparison");
    expect(result, 195, 180, clear, "skinned mesh ignores rigid transform");
    expect(result, 555, 180, 0xff2090d0, "bone palette and vertex color");
    expect(result, 315, 180, 0xff7f0080, "alpha blending");
    expect(result, 75, 290, white, "overlay matrix offset");
    const auto composed = result;
    draw();
    require(composed == result, "overlay accumulated into retained world");
    hud.draws.back().world = translate(0.75f, -0.6f);
    draw();
    expect(result, 75, 290, clear, "old HUD removal");
    expect(result, 555, 290, white, "new HUD position");
    expect(result, 75, 70, red, "retained world");
    hud.draws.back().world = translate(-0.75f, 1 - 2.f * 290 / height);
    renderer.resetWorld();
    draw();
    require(uploaded == result, "reset leaked a previous world");
    require(renderer.world(world()), "second world");
    renderer.resetWorld();
    draw();
    require(uploaded == result, "reset retained a pending world");
    // Exercise the console submission path without a window. No CPU
    // readback until the third submission reuses the preceding world.
    Pixels discard;
    require(renderer.world(world()), "queued world");
    require(renderer.overlay(hud, background, discard, true) && discard.empty(), "unexpected readback");
    require(renderer.world(world()), "reuse after queued world");
    require(renderer.overlay(hud, background, discard, true) && discard.empty(), "second queued frame");
    draw();
    require(result == composed, "queued geometry or retained world changed");
    std::puts("PASS Vulkan transforms, culling, sampling, skinning, depth, blending and history");
    testTrackMotion(renderer, background);
    testStageLight(renderer, background);
}
