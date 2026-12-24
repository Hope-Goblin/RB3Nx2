// SPDX-License-Identifier: GPL-2.0-only
// Windows host integration test. C++23, -mssse3, -I<repo>, -I<sdk/include>.
// Link guest/{scene,draw_rect,draw_mesh,ring,mmio}.cpp, guestmem/arena.cpp,
// src/Render/sync_gpu/sync_cp.cpp and the five Render sources in sources.txt.
// The title entrypoints below stand in for PPC calls. The arena, capture,
// rasterizer, VdSwap, MMIO handler and command processor are production code.
#include "../guest/scene.h"
#include "../guest/stage_draw.h"
#include "../guest/draw_rect.h"
#include "../guest/display_rect.h"
#include "../guestmem/arena.h"
#include "src/Render/sync_gpu/sync_cp.h"
#include <rex/ppc/context.h>
#include <rex/system/mmio_handler.h>
#include "guest/menu_backdrop.h"
#include "guest/menu_motion.h"
#include "guest/venue_render.h"
#include "guest/worker_hooks.h"
#include "guest/song_clock.h"
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string_view>

#ifdef NDEBUG
#error Enable assertions to run this test
#endif

REX_EXTERN(RndCam__Select);
REX_EXTERN(DxCam__Select);
REX_EXTERN(RndShader__SelectConfig);
REX_EXTERN(DxMesh__DrawShowing);
REX_EXTERN(DxParticleSys__DrawParticles);
REX_EXTERN(RndParticleSys__MoveParticles);
REX_EXTERN(TrackDir__DrawShowing);
REX_EXTERN(GemTrack__Hit);
REX_EXTERN(GemTrack__Miss);
REX_EXTERN(DxMultiMesh__DrawShowing);
REX_EXTERN(OutfitConfig__CompressTextures);
REX_EXTERN(OutfitConfig__MatSwap__Compose);
REX_EXTERN(__imp__OutfitConfig__MatSwap__Compose){ctx.r3.u64=123;}
REX_EXTERN(DxMesh__DrawFaces);
REX_EXTERN(DxTex__MakeDrawTarget);
REX_EXTERN(DxTex__FinishDrawTarget);
REX_EXTERN(DxRnd__DrawRect_82733538);
REX_EXTERN(DxRnd__Present);
REX_EXTERN(DxRnd__DoPostProcess);
REX_EXTERN(__imp__VdInitializeRingBuffer);
REX_EXTERN(__imp__VdEnableRingBufferRPtrWriteBack);
REX_EXTERN(__imp__VdSwap);

namespace {
using U = std::uint32_t;
namespace gpu = band3::render::sync_gpu;
constexpr U width = 1280, height = 720, ring = 0x10000, wb = 0x11000, front = 0x20000;
constexpr U vertex = 0x12000, indices = 0x12100, stack = 0x71000000;
constexpr U rnd = 0x1000000, rect = rnd + 0x100, red = rnd + 0x120, blue = rnd + 0x130;
constexpr U mesh = rnd + 0x200, mat = rnd + 0x400, vb = rnd + 0x600, ib = rnd + 0x620;
constexpr U cam = rnd + 0x800, target = rnd + 0xc00;
constexpr U multi = rnd + 0xd00;
static U selects=0;
constexpr U wptr = 0x7fc80000 + 4 * gpu::reg::CP_RB_WPTR;
enum Hook : U { RndCam, DxCam, Shader, Showing, Faces, Make, Finish, Rect, Present, Post, Count };
std::array<U, Count> calls{};
std::uint8_t* expectedBase{};
U presented = 0;
bool initialClear = false;
bool movieTest = false, postTest = false;
U expectedCenter{}, expectedCorner{};

U result(Hook which) { return 0x12340000u + which; }
void original(Hook which, PPCContext& ctx, std::uint8_t* base, U arg) {
    assert(base == expectedBase && ctx.r3.u32 == arg);
    ++calls[which];
    // Deliberately clobber volatile parameters. The wrappers must read their
    // input before dispatch and preserve the original function's output.
    ctx.r3.u64 = result(which);
    ctx.r4.u64 = ctx.r5.u64 = ctx.r6.u64 = 0xffffffffu;
    ctx.r7.u64 = ctx.r8.u64 = ctx.r9.u64 = 0xffffffffu;
}
} // namespace

REX_EXTERN(rex_sub_828644C0);
REX_EXTERN(rex_sub_828640D0);
REX_EXTERN(rex_sub_82863B70);
namespace {
enum Emit : U {Indexed, Batch, User};
constexpr U marker=0x55110000;
std::array<U,3> forwarded{},skipped{};
void emulate(Emit which,PPCContext& ctx) {
    ++forwarded[which];
    ctx.r3.u64=marker+which;
}
void packet(PPCFunc* fn,Emit which,U lr,std::uint8_t* base,bool skip){
    PPCContext local{};
    local.r3.u64=0x1234;
    local.r4.u64=0x9876;
    local.lr=lr;
    const auto before=forwarded[which];
    fn(local,base);
    assert(forwarded[which]==before+!skip);
    assert(local.lr==lr && local.r4.u64==0x9876);
    assert(local.r3.u64==(skip?0x1234:marker+which));
    if(skip)++skipped[which];
}
bool testingEmit=false,emitPost=false;
}
REX_EXTERN(__imp__rex_sub_828644C0){emulate(Indexed,ctx);}
REX_EXTERN(__imp__rex_sub_828640D0){emulate(Batch,ctx);}
REX_EXTERN(__imp__rex_sub_82863B70){emulate(User,ctx);}
REX_EXTERN(__imp__RndCam__Select) { original(RndCam, ctx, base, cam); }
REX_EXTERN(__imp__DxMesh__SetTransforms) { ctx.r3.u64=0x809; }
REX_EXTERN(ProcCounter__ProcCommands);
REX_EXTERN(__imp__ProcCounter__ProcCommands) { ctx.r3.u64=7; }
extern "C" bool band3_stage_native(const unsigned char*,unsigned,unsigned) noexcept;
REX_EXTERN(__imp__NgMat__SetRegularShaderConst) { ctx.r3.u64=0x810; }
REX_EXTERN(__imp__DxCam__Select) { original(DxCam, ctx, base, cam); }
REX_EXTERN(__imp__RndShader__SelectConfig) { original(Shader, ctx, base, mat); }
REX_EXTERN(__imp__DxMultiMesh__DrawShowing) {
    assert(ctx.r3.u32==multi);
    for(U i=0;i<selects;++i){
        ctx.r3.u64=mat;
        RndShader__SelectConfig(ctx,base);
        assert(ctx.r3.u32==result(Shader));
        if(testingEmit)packet(rex_sub_828640D0,Batch,0x8273f5d4,base,true);
    }
    ctx.r3.u64=789;
}
REX_EXTERN(__imp__DxMesh__DrawFaces) {
    if(testingEmit)packet(rex_sub_828644C0,Indexed,0x82737f18,base,true);
    original(Faces, ctx, base, mesh);
}
REX_EXTERN(__imp__DxTex__MakeDrawTarget) { original(Make, ctx, base, target); }
REX_EXTERN(__imp__DxTex__FinishDrawTarget) { original(Finish, ctx, base, target); }
REX_EXTERN(__imp__DxRnd__Present) { original(Present, ctx, base, rnd); }
REX_EXTERN(__imp__DxRnd__DoPostProcess) {
    // Post-processing reuses DrawRect for scratch surfaces. Even when a
    // full red temporary rectangle was drawn, only the caller's UI belongs
    // on the final picture.
    PPCContext local=ctx;
    local.r4.u64=rect;local.r5.u64=0;local.r6.u64=6;local.r7.u64=red;
    local.r8.u64=local.r9.u64=0;
    U before=calls[Rect];
    DxRnd__DrawRect_82733538(local,base);
    assert(calls[Rect]==before+1 && local.r3.u32==result(Rect));
    original(Post,ctx,base,rnd);
}
REX_EXTERN(__imp__DxParticleSys__DrawParticles) {ctx.r3.u64=0x405;}
REX_EXTERN(NgLight__RenderShadows);
REX_EXTERN(RndShadowMap__PrepShadow);
REX_EXTERN(RndVelocityBuffer__Draw);
static int unseenPasses=0;
REX_EXTERN(__imp__NgLight__RenderShadows) {++unseenPasses;}
REX_EXTERN(__imp__RndShadowMap__PrepShadow) {++unseenPasses;ctx.r3.u64=1;}
REX_EXTERN(__imp__RndVelocityBuffer__Draw) {++unseenPasses;ctx.r3.u64=1;}
REX_EXTERN(RndTexBlender__DrawShowing);
REX_EXTERN(NgSpotlightDrawer__RenderScene);
REX_EXTERN(RndSoftParticleBuffer__DoPost);
REX_EXTERN(NgPostProc__DoBloom);
REX_EXTERN(NgDOFProc__DoPost);
REX_EXTERN(__imp__RndTexBlender__DrawShowing) {++unseenPasses;}
REX_EXTERN(__imp__NgSpotlightDrawer__RenderScene) {++unseenPasses;}
REX_EXTERN(__imp__RndSoftParticleBuffer__DoPost) {++unseenPasses;}
REX_EXTERN(__imp__NgPostProc__DoBloom) {++unseenPasses;}
REX_EXTERN(__imp__NgDOFProc__DoPost) {++unseenPasses;}
REX_EXTERN(ObjPtrList_CharWeightSetter_ObjectDir__clear) {}
PPCFunc* rex::runtime::ResolveIndirectFunction(uint32_t) {return nullptr;}
REX_EXTERN(RndTransformable__WorldXfm_Force) {}
namespace { unsigned moves; double moved,movedLast; }
REX_EXTERN(__imp__RndParticleSys__MoveParticles) {
    ++moves;moved+=ctx.f2.f64;movedLast=ctx.f1.f64;ctx.r3.u64=0;
}
REX_EXTERN(__imp__TrackDir__DrawShowing) {ctx.r3.u64=0x406;}
REX_EXTERN(__imp__GemTrack__Hit) {ctx.r3.u64=0x407;}
REX_EXTERN(__imp__GemTrack__Miss) {ctx.r3.u64=0x408;}
REX_EXTERN(__imp__DxMesh__DrawShowing) {
    assert(ctx.r3.u32 == mesh && base == expectedBase);
    ctx.r3.u64 = mat;
    RndShader__SelectConfig(ctx, base);
    assert(ctx.r3.u64 == result(Shader));
    ctx.r3.u64 = mesh;
    DxMesh__DrawFaces(ctx, base);
    assert(ctx.r3.u64 == result(Faces));
    ctx.r3.u64 = mesh;
    original(Showing, ctx, base, mesh);
}
REX_EXTERN(__imp__DxRnd__DrawRect_82733538) {
    assert(ctx.r4.u32 == rect && ctx.r5.u32 == (movieTest ? mat : 0));
    assert(ctx.r6.u32 == 6 || (movieTest && ctx.r6.u32 == 11));
    assert(ctx.r7.u32 == red || ctx.r7.u32 == blue);
    assert(!ctx.r8.u32 && !ctx.r9.u32);
    if(testingEmit || emitPost)packet(rex_sub_82863B70,User,0x82733ab4,base,testingEmit);
    original(Rect, ctx, base, rnd);
}

extern "C" bool band3_present_frame(const U* pixels, U w, U h) {
    assert(pixels && w == width && h == height);
    if(movieTest || postTest){
        const U mask = movieTest ? 0xffffffffu : 0xffffffu;
        if((pixels[(h/2)*w+w/2]&mask)!=expectedCenter || (pixels[0]&mask)!=expectedCorner)
            std::fprintf(stderr,"swap %u center %08x vs %08x, corner %08x vs %08x\n",presented,
                pixels[(h/2)*w+w/2]&mask,expectedCenter,pixels[0]&mask,expectedCorner);
        assert((pixels[(h / 2) * w + w / 2] & mask) == expectedCenter);
        assert((pixels[0] & mask) == expectedCorner);
        ++presented;
        return true;
    }
    assert(presented < 2);
    if(!initialClear){
        for(U i=0;i<w*h;++i)assert(pixels[i]==0xff000000u);
        initialClear=true;
        return true;
    }
    // RGBA8, red in the low byte. The second swap adds a green triangle.
    const auto rgb = [&](U x, U y) { return pixels[x + y * w] & 0xffffffu; };
    if(presented){
        assert(rgb(31,18)==0 && rgb(32,17)==0 && rgb(32,18)==0xff);
        assert(rgb(1247,701)==0xff && rgb(1248,701)==0 && rgb(1247,702)==0);
    }else assert(rgb(12, 12) == 0xff && rgb(w - 13, h - 13) == 0xff);
    assert(rgb(w / 2, h / 2) == (presented ? 0xff00u : 0xffu));
    ++presented;
    return true;
}

int main() {
    using namespace band3::nx2;
    {
        MenuMotion menu;
        assert(menu.background(100,0));
        assert(!menu.background(110,11));
        assert(menu.background(105,10));
        assert(!menu.background(21,2));
        assert(!menu.background(60,21));
        assert(!menu.background(96,5));
        assert(menu.background(90,0));
        assert(!MenuMotion::panel(70,70,1));
        assert(MenuMotion::panel(70,56,0));
        assert(!MenuMotion::panel(70,55,0));
        assert(!MenuMotion::panel(0,56,0));
    }
    {
        using namespace band3::render;
        VenueRender work;
        FrameCapture split;
        split.draws.resize(3);
        split.draws[1].rect[2]=119;
        split.draws[2].rect[2]=217;
        split.proc_cmds=kProcWorld;
        split.post_boundary=2;
        assert(!VenueRender::canSplit(split) && !work.split(split));
        auto& pass=split.passes.emplace_back();
        pass.draw_count=2;
        assert(!VenueRender::canSplit(split) && !work.split(split));
        pass.draw_count=3;
        pass.tex_obj=42;
        assert(!VenueRender::canSplit(split) && !work.split(split) && split.draws.size()==3);
        pass.tex_obj=0;
        assert(VenueRender::canSplit(split) && split.post_boundary==2 && split.draws.size()==3);
        split.post_boundary=3;
        assert(VenueRender::canSplit(split)); // a complete venue with no HUD
        split.post_boundary=4;
        assert(!VenueRender::canSplit(split));
        split.post_boundary=2;
        assert(work.split(split));
        assert(work.scene.draws.size()==2 && work.scene.draws[1].rect[2]==119);
        assert(work.scene.passes[0].draw_count==2);
        assert(split.post_boundary==0 && split.passes[0].draw_count==1);
        assert(split.draws.size()==1 && split.draws.front().rect[2]==217);
        std::vector<uint32_t> picture(640*360,0xff112233);
        assert(!work.resolve(picture));
        work.image.assign(320*180,0xffffffff);
        assert(!work.resolve(picture));
        work.image.assign(640*360,0xff000000);
        assert(!work.resolve(picture) && picture.back()==0xff112233);
        work.image[0]=0xffffffff;
        work.image.back()=0xff00ffff;
        const auto* done=work.image.data();
        const auto* prior=picture.data();
        assert(work.resolve(picture));
        assert(picture.data()==done && work.image.data()==prior);
        assert(picture[0]==0xffffffff && picture[1]==0xff000000);
        assert(picture[640]==0xff000000 && picture[641]==0xff000000);
        assert(picture[359*640+638]==0xff000000 && picture.back()==0xff00ffff);
    }
    EnterBackdrop("sync_audio_net_screen");
    assert(activeBackdrop==Backdrop::off);
    EnterBackdrop("restart_sync_audio_net_screen");
    EnterBackdrop("sync_audio_net_screen");
    assert(activeBackdrop==Backdrop::stage);
    EnterBackdrop("restart_sync_audio_net_screen");
    EnterBackdrop("lose_screen");
    EnterBackdrop("sync_audio_net_screen");
    assert(activeBackdrop==Backdrop::off);
    fastMenus=false;
    EnterBackdrop("restart_sync_audio_net_screen");
    EnterBackdrop("sync_audio_net_screen");
    assert(activeBackdrop==Backdrop::off);
    fastMenus=true;
    guestmem::Arena arena;
    assert(!BindScene(arena) && arena.Reserve());
    assert(arena.Commit(rnd, 4096) && arena.Commit(stack, 4096));
    assert(arena.CommitPhysical(ring, 0x3000) && arena.CommitPhysical(front, width * height * 4));
    expectedBase = arena.Base();
    auto mmio = rex::runtime::MMIOHandler::Install(expectedBase,
        expectedBase + guestmem::kPhysicalBase, expectedBase + guestmem::kArenaBytes,
        nullptr, nullptr, nullptr, nullptr);
    assert(mmio && BindScene(arena) && !BindScene(arena));
    assert(BindRing(arena, *mmio, {PresentScene, nullptr}));
    const gpu::SwapPacket swap{0x53574150, front, width, height, {}, 0};
    auto* first=arena.TranslatePhysical(front,4);
    *first=1;
    bool needsDecoder=false;
    try{PresentScene(swap);}catch(const std::runtime_error&){needsDecoder=true;}
    assert(needsDecoder && !initialClear);
    *first=0;
    assert(PresentScene(swap) && initialClear);

    auto put = [&](U at, U word) {
        auto* p = arena.Translate(at, 4);
        assert(p);
        gpu::StoreBE32(p, word);
    };
    auto f = [&](U at, float value) { put(at, std::bit_cast<U>(value)); };
    {
        // A separate page for each group of synthetic TU5 objects.
        constexpr U model=0x01100000,material=model+0x200,palette=model+0x400;
        constexpr U joint=model+0x600,manager=model+0x800,render=model+0xa00;
        assert(arena.Commit(model,4096) && arena.Commit(0x82c76000,4096));
        put(0x82c76b68,render);put(0x82c76ce0,manager);
        put(model+0xf8,material);
        auto byte=[&](U at)->uint8_t&{return *arena.Translate(at,1);};
        byte(model+0x134)=9;
        std::vector<U> evaluated;
        bool noVelocity=false;
        const auto ready=[&]{return ReadyStageTransforms(arena,model,noVelocity,[&](U at){evaluated.push_back(at);byte(at+0x9c)=0;});};
        assert(ready() && evaluated.empty());
        assert(byte(manager+12)==9 && gpu::LoadBE32(arena.Translate(manager+16,4))==0);
        byte(model+0xc0)=1;
        assert(ready() && evaluated==std::vector<U>{model+0x24}); // WorldXfm_Force
        evaluated.clear();
        byte(model+0xc0)=0;
        put(model+0x114,palette);put(model+0x118,palette+76);
        assert(!ready()); // Null joint
        put(palette+8,joint);
        assert(ready());
        assert(gpu::LoadBE32(arena.Translate(manager+16,4))==1);
        put(manager+16,42);
        for(auto at:{model+0x140,material+0x10c,material+0xac,render+0xfc}){
            byte(at)=1;
            assert(!ready() && evaluated.empty());
            byte(at)=0;
        }
        // Without a motion blur pass the velocity list is dropped, as the
        // title does itself after using it.
        byte(model+0x140)=1;noVelocity=true;
        assert(ready() && !byte(model+0x140));
        put(model+0x118,palette+77);
        assert(!ready());
        put(manager+16,42);
        // Nothing is evaluated for a list with a bad entry. A good one goes in order.
        put(model+0x118,palette+152);put(palette+76+8,0);
        byte(joint+0x9c)=1;
        assert(!ready() && evaluated.empty());
        assert(gpu::LoadBE32(arena.Translate(manager+16,4))==42);
        put(palette+76+8,joint+0x100);byte(joint+0x19c)=1;
        assert(ready() && evaluated==(std::vector<U>{joint,joint+0x100}));
        put(manager+16,42);put(model+0x118,palette+77);
        assert(!ready());
        assert(gpu::LoadBE32(arena.Translate(manager+16,4))==42);
        assert(arena.Decommit(model,4096) && arena.Decommit(0x82c76000,4096));
        std::puts("PASS native palette, dirty transforms, velocity, fur, alternate passes and malformed lists");
    }
    constexpr U timeSlot=0x82e051a0u+40,unit=0x82e05280;
    assert(!SongClockMs(arena));
    assert(arena.Commit(0x82e05000,4096));
    put(timeSlot,unit);
    f(unit+16,23.125f);assert(SongClockMs(arena)==23125);
    f(unit+16,-1.25f);assert(SongClockMs(arena)==-1250);
    f(unit+16,0);assert(SongClockMs(arena)==0);
    put(unit+16,0x7fc00000);assert(!SongClockMs(arena));
    put(unit+16,0x7f800000);assert(!SongClockMs(arena));
    put(timeSlot,0xfffffff8);assert(!SongClockMs(arena));
    put(timeSlot,unit+1);assert(!SongClockMs(arena));
    put(timeSlot,0);assert(!SongClockMs(arena));
    put(rnd + 0x3c, width);
    put(rnd + 0x40, height);
    f(rect + 8, width);
    f(rect + 12, height);
    f(red, 1);
    f(red + 12, 1);
    f(blue + 8, 1);
    f(blue + 12, 1);

    // Identity camera and mesh. The nested shader selects the material,
    // so an integration that forgets its mesh scope cannot capture this.
    for (U i = 0; i < 4; ++i) {
        f(cam + 0x2ec + i * 20, 1);
        f(mesh + 0x80 + i * 20, 1);
        f(mat + 0x2c + i * 4, 1);
    }
    put(mat + 0x28, 1);
    *arena.Translate(mat + 0x9a, 1) = 1;
    put(mesh + 0x160, 1);
    put(mesh + 0x164, vb);
    put(mesh + 0x168, 3 * 36);
    put(mesh + 0x16c, ib);
    put(vb + 0x18, vertex | 3);
    put(vb + 0x1c, 3 * 36);
    put(ib + 0x18, indices);
    put(ib + 0x1c, 6);
    constexpr float positions[3][2] = {{-.75f, -.75f}, {0, .75f}, {.75f, -.75f}};
    for (U i = 0; i < 3; ++i) {
        const U p = 0xa0000000u + vertex + i * 36;
        f(p, positions[i][0]);
        f(p + 4, positions[i][1]);
        f(p + 8, .5f);
        put(p + 12, 0xff00ff00);
    }
    put(0xa0000000u + indices, 1); // three big-endian u16 indices: 0,1,2
    put(0xa0000000u + indices + 4, 2 << 16);

    PPCContext ctx{};
    ctx.r3.u64=0x1120;
    ProcCounter__ProcCommands(ctx,expectedBase);
    assert(ctx.r3.u64==7);
    for(unsigned k=0;k<=6;++k)assert(!band3_stage_native(expectedBase,k,mat));
    ctx.r3.u64=0;
    {
        // The software picture keeps every offscreen pass of the title.
        const auto keep=ctx;
        NgLight__RenderShadows(ctx,expectedBase);
        RndShadowMap__PrepShadow(ctx,expectedBase);
        assert(ctx.r3.u64==1);
        RndVelocityBuffer__Draw(ctx,expectedBase);
        assert(ctx.r3.u64==1 && unseenPasses==3);
        RndTexBlender__DrawShowing(ctx,expectedBase);
        NgSpotlightDrawer__RenderScene(ctx,expectedBase);
        RndSoftParticleBuffer__DoPost(ctx,expectedBase);
        NgPostProc__DoBloom(ctx,expectedBase);
        NgDOFProc__DoPost(ctx,expectedBase);
        assert(unseenPasses==8);
        ctx=keep;
    }
    DxParticleSys__DrawParticles(ctx,expectedBase);
    assert(ctx.r3.u64==0x405);
    {
        // A late picture advances small effects in 60 Hz steps, ending at the
        // same time. A normal step, a pause and a big system stay whole.
        auto move=[&](U sys,double now,double step){
            moves=0;moved=0;
            ctx.r3.u64=sys;ctx.f1.f64=now;ctx.f2.f64=step;
            RndParticleSys__MoveParticles(ctx,expectedBase);
            return moves;
        };
        constexpr U sys=0x5000000;
        assert(arena.Commit(sys,4096));put(sys+0x104,12);
        assert(move(sys,100,0.5)==1 && move(sys,100,0.6)==1 && move(sys,100,30)==1 && move(sys,100,0)==1);
        assert(move(sys,100,1.5)==3 && std::abs(moved-1.5)<1e-6 && movedLast==100);
        assert(move(sys,100,1.0)==2 && move(sys,100,4.0)==8);
        put(sys+0x104,400);assert(move(sys,100,1.5)==1);
        put(sys+0x104,0);assert(move(sys,100,1.5)==1);
        assert(arena.Decommit(sys,4096));
        std::puts("PASS late particle steps");
    }
    TrackDir__DrawShowing(ctx,expectedBase);
    assert(ctx.r3.u64==0x406);
    GemTrack__Hit(ctx,expectedBase);
    assert(ctx.r3.u64==0x407);
    GemTrack__Miss(ctx,expectedBase);
    assert(ctx.r3.u64==0x408);
    auto call = [&](PPCFunc* fn, Hook which, U arg) {
        ctx.r3.u64 = arg;
        fn(ctx, expectedBase);
        assert(ctx.r3.u64 == result(which) && ctx.r4.u64 == 0xffffffffu);
    };
    auto fill = [&](U color, U shader=6) {
        ctx.r4.u64 = rect;
        ctx.r5.u64 = movieTest ? mat : 0;
        ctx.r6.u64 = shader;
        ctx.r7.u64 = color;
        ctx.r8.u64 = ctx.r9.u64 = 0;
        call(DxRnd__DrawRect_82733538, Rect, rnd);
    };
    ctx.r3.u64 = ring;
    ctx.r4.u64 = 9;
    __imp__VdInitializeRingBuffer(ctx, expectedBase);
    ctx.r3.u64 = wb;
    ctx.r4.u64 = 6;
    __imp__VdEnableRingBufferRPtrWriteBack(ctx, expectedBase);

    constexpr U alias = 0xe0000000u + front - 4096;
    put(stack + 0x54, stack + 0x12c);
    put(stack + 0x5c, stack + 0x130);
    put(stack + 0x104, alias | 6);
    put(stack + 0x108, ((height - 1) << 13) | (width - 1));
    put(stack + 0x120, alias);
    put(stack + 0x124, 6);
    put(stack + 0x12c, width);
    put(stack + 0x130, height);
    auto readback = [&] { return gpu::LoadBE32(arena.TranslatePhysical(wb, 4)); };
    auto submit = [&](U start) {
        ctx.r1.u64 = stack;
        ctx.r3.u64 = 0xc0000000u + ring + start * 4;
        ctx.r4.u64 = stack + 0x100;
        ctx.r8.u64 = stack + 0x120;
        ctx.r9.u64 = stack + 0x124;
        ctx.r10.u64 = stack + 0x128;
        __imp__VdSwap(ctx, expectedBase);
        assert(readback() == start && presented == start / 64);
        assert(mmio->CheckStore(wptr, start + 64));
        assert(readback() == start + 64 && presented == start / 64 + 1);
    };

    call(RndCam__Select, RndCam, cam);
    call(DxCam__Select, DxCam, cam);
    fill(red);
    call(DxTex__MakeDrawTarget, Make, target);
    call(DxTex__MakeDrawTarget, Make, target);
    call(DxTex__FinishDrawTarget, Finish, target);
    fill(blue); // still in the outer target
    assert(!PresentScene(swap) && !presented);
    call(DxTex__FinishDrawTarget, Finish, target);
    submit(0);
    assert(!PresentScene(swap));

    fill(red);
    call(DxMesh__DrawShowing, Showing, mesh);
    outputRect={32,18,1216,684};
    submit(64);
    call(DxMesh__DrawFaces, Faces, mesh); // scope restored; must not capture
    assert(!PresentScene(swap));
    assert((calls == std::array<U, Count>{1, 1, 1, 1, 2, 2, 2, 3}));

    // A failed swap is fatal to the ring. Do it last, then verify it did
    // not acknowledge the command or replay the previous frame.
    bool rejected = false;
    try { submit(128); } catch (const std::runtime_error& err) {
        rejected = std::string_view(err.what()) == "GPU frame presentation unavailable";
    }
    assert(rejected && readback() == 128 && presented == 2);
    UnbindRing();
    UnbindScene();
    assert(!PresentScene(swap));

    // Simulate a late graphics worker. The producer can present twice with
    // the same movie target and plane addresses before either swap arrives.
    // Queue the actual Y/Cr/Cb capture, including the offscreen conversion.
    movieTest = true;
    presented = 0;
    assert(BindScene(arena));
    constexpr U y = rnd + 0x1000, cr = y + 0x100, cb = y + 0x200;
    assert(arena.Commit(y, 4096) && arena.CommitPhysical(0x500000, 0x200000));
    auto plane = [&](U tex, U addr, U w, U h, std::uint8_t sample) {
        put(tex + 0x78, tex + 0x80);
        U fetch = tex + 0x80 + 0x1c;
        put(fetch, (w >> 5) << 22);
        put(fetch + 4, addr | 2); // k_8
        put(fetch + 8, (w - 1) | ((h - 1) << 13));
        put(fetch + 20, 1 << 9); // 2D
        const U bytes = ((w + 255) & ~255u) * h;
        auto* p = arena.TranslatePhysical(addr, bytes);
        assert(p);
        std::fill_n(p, bytes, sample);
    };
    *arena.Translate(mat + 0x9a, 1) = 0;
    auto queueMovie = [&](U luma, U redChroma, U blueChroma) {
        plane(y, 0x500000, width, height, luma);
        plane(cr, 0x600000, width/2, height/2, redChroma);
        plane(cb, 0x680000, width/2, height/2, blueChroma);
        put(mat + 0x94, y);
        put(mat + 0xf4, cr);
        put(mat + 0xe8, cb);
        call(DxTex__MakeDrawTarget, Make, target);
        fill(red, 11);
        call(DxTex__FinishDrawTarget, Finish, target);
        put(mat + 0x94, target);
        fill(red);
        call(DxRnd__Present, Present, rnd);
    };
    auto expect = [&](U center, U corner) {
        expectedCenter = center;
        expectedCorner = corner;
        U previous = presented;
        auto packet = swap;
        packet.index = previous + 1;
        assert(PresentScene(packet) && presented == previous + 1);
    };
    queueMovie(81, 240, 90); // red with overscan
    outputRect = {};
    queueMovie(41, 110, 240); // blue without overscan
    assert(!presented && calls[Present] == 2);
    call(DxTex__MakeDrawTarget, Make, target);
    expect(0xff0000ff, 0xff000000);
    call(DxTex__FinishDrawTarget, Finish, target);
    expect(0xffff0001, 0xffff0001);
    queueMovie(0, 128, 128); // real black movie frame
    queueMovie(145, 34, 54);
    expect(0xff000000, 0xff000000);
    expect(0xff02ff01, 0xff02ff01);
    call(DxRnd__Present, Present, rnd); // actual empty transition
    expect(0xff000000, 0xff000000);
    assert(calls[Present] == 5 && presented == 5);
    UnbindScene();

    // The title draws the world on one frame and processes it on the next.
    // A partial panel on a world tick holds the last complete picture.
    // The next post must remove the HUD if the guest has stopped drawing it.
    movieTest = false;
    postTest = true;
    presented = 0;
    assert(BindScene(arena));
    auto queueScene = [&](U proc, U world, U overlay, U overlayCount=1) {
        if(world) fill(world);
        put(rnd + 0x16c, proc);
        call(DxRnd__DoPostProcess, Post, rnd);
        if(overlay){
            f(rect + 8, 64);
            f(rect + 12, 64);
            for(U i=0;i<overlayCount;++i)fill(overlay);
            f(rect + 8, width);
            f(rect + 12, height);
        }
        call(DxRnd__Present, Present, rnd);
    };
    constexpr U r = 0x0000ff, b = 0xff0000;
    queueScene(7, red, 0);
    expect(r, r);
    queueScene(1, red, blue);
    queueScene(2, 0, 0);
    expect(r, b);
    expect(r, r);
    queueScene(1, blue, 0);
    queueScene(2, 0, red);
    expect(r, r); // previous post picture while preparing the blue world
    expect(b, r); // new world plus this frame's HUD
    queueScene(1, blue, blue); // new partial panel with no label
    queueScene(2, 0, 0);
    expect(b, r); // preserve the text from the last post
    expect(b, b); // new post removes that text
    assert(calls[Post] == 7 && calls[Present] == 12 && presented == 7);
    UnbindScene();

    // A menu still contains only the pre-UI image. Check that each post
    // paints a new overlay, a blank post removes it and the title resumes
    // normal world rendering outside these menus.
    presented=0;
    assert(BindScene(arena));
    assert(MenuBackdrop("tv3_a_screen")==Backdrop::scene);
    assert(MenuBackdrop("game_screen")==Backdrop::stage);
    StageCadence cadence{};
    auto start=StageCadence::Clock::now();
    cadence.captured(start);
    for(U i=0;i<3;++i)assert(!cadence.refresh(start+std::chrono::seconds(1)));
    assert(cadence.refresh(start+std::chrono::seconds(1)));
    cadence.captured(start);
    for(U i=0;i<15;++i)assert(!cadence.refresh(start));
    assert(cadence.refresh(start));
    activeBackdrop=MenuBackdrop("first_time_calibration");
    // Do not set the compression flag at OutfitConfig + 0x44. The
    // full game must still do all ordinary character loading itself.
    {
        PPCContext outfit{};
        outfit.r3.u64=mesh;
        auto* field=arena.Translate(mesh+68,4);
        std::array<unsigned char,4> saved{};
        std::memcpy(saved.data(),field,4);
        OutfitConfig__CompressTextures(outfit,expectedBase);
        assert(outfit.r3.u32==mesh && !std::memcmp(saved.data(),field,4));
        OutfitConfig__MatSwap__Compose(outfit,expectedBase);
        assert(outfit.r3.u32==123);
    }
    queueScene(1,red,0);
    expect(r,r);
    queueScene(2,0,blue);
    expect(r,b);
    // A confirmed world can drop the draw before any shader work. Offscreen
    // targets must still receive their own draw under the same frame command.
    put(rnd+0x16c,1);
    auto prior=calls;
    ctx.r3.u64=mesh;
    DxMesh__DrawShowing(ctx,expectedBase);
    assert(calls==prior && ctx.r3.u32==mesh);
    call(DxTex__MakeDrawTarget,Make,target);
    call(DxMesh__DrawShowing,Showing,mesh);
    call(DxTex__FinishDrawTarget,Finish,target);
    assert(calls[Showing]==prior[Showing]+1 && calls[Faces]==prior[Faces]+1);
    queueScene(1,blue,0);
    queueScene(2,0,red);
    expect(r,b);
    expect(r,r);
    queueScene(1,0,0);
    queueScene(2,0,0);
    expect(r,r);
    expect(r,r);
    for(U i=0;i<18;i++){
        queueScene(1,blue,0);
        queueScene(2,0,blue);
        expect(r,i?b:r);
        expect(r,b);
    }
    activeBackdrop=MenuBackdrop("preloading_screen");
    queueScene(7,red,0);
    expect(r,r);
    // Live menu scenery can replace the image under the overlay. A world
    // containing only a background must not take the labels off screen.
    for(auto screen:{"splash_screen","main_hub_screen","song_select_screen","part_difficulty_screen"}){
        activeBackdrop=MenuBackdrop(screen);
        queueScene(1,red,0);expect(r,r);
        queueScene(2,0,blue);expect(r,b);
        queueScene(1,red,0);expect(r,b);
        queueScene(2,0,blue);expect(r,b);
        queueScene(1,blue,0);expect(r,b);
        queueScene(2,0,red);expect(SceneGpuActive()?b:r,r);
        queueScene(1,red,0);expect(SceneGpuActive()?b:r,r);
        queueScene(2,0,blue);expect(r,b);
        queueScene(1,red,0);expect(r,b);
        queueScene(2,0,blue,12);expect(r,b);
        queueScene(1,blue,red,12);
        const bool early=SceneGpuActive() && activeBackdrop!=Backdrop::title;
        expect(early?b:r,early?r:b);
        queueScene(2,0,red,12);expect(SceneGpuActive()?b:r,r);
        queueScene(1,red,blue,8);expect(SceneGpuActive()?b:r,r);
        queueScene(2,0,blue,12);expect(r,b);
        activeBackdrop=Backdrop::off;
        queueScene(7,red,0);expect(r,r);
    }
    std::puts("PASS menu world updates, preserved labels, cross-screen reset and software fallback");
    // Any other screen keeps the compositor's exact order. Each new world
    // appears with its own overlay, never late and never over an old one.
    for(auto screen:{"tv3_a_screen","coop_endgame_screen"}){
        activeBackdrop=MenuBackdrop(screen);++backdropSerial;
        queueScene(1,red,0);expect(r,r);
        queueScene(2,0,blue);expect(r,b);
        for(U i=0;i<20;++i){
            const bool even=!(i&1);
            queueScene(1,even?blue:red,0);expect(even?r:b,even?b:r);
            queueScene(2,0,even?red:blue);expect(even?b:r,even?r:b);
        }
        activeBackdrop=Backdrop::off;
        queueScene(7,red,0);expect(r,r);
    }
    std::puts("PASS world and overlay of unlisted scenes stay in step");
    activeBackdrop=MenuBackdrop("game_screen");
    queueScene(1,red,0);expect(r,r);
    queueScene(2,0,blue);expect(r,b);
    // No software worker has been requested yet. The serial fallback
    // refreshes on the sixteenth panel. Vulkan retains each newly drawn
    // venue on the device and shows it on the very next complete post.
    assert(expandedCaptureCaches);
    const bool streamingGpu=SceneGpuActive();
    for(U i=0;i<16;++i){
        queueScene(1,blue,0);
        expect(streamingGpu && i?b:r,(i&1)?r:b);
        queueScene(2,0,(i&1)?blue:red);
        expect(streamingGpu?b:r,(i&1)?b:r);
    }
    queueScene(1,blue,0);expect(streamingGpu?b:r,b);
    queueScene(2,0,red);expect(b,r);
    assert(expandedCaptureCaches && SceneGpuActive()==streamingGpu);
    if(streamingGpu){
        // Queue a world with a complete HUD followed by a blank post.
        // The packed venue must exclude the HUD, and recycling a draw
        // allocation cannot invalidate either of the two queued packets.
        for(U i=0;i<4;++i){
            fill(i&1?blue:red);
            put(rnd+0x16c,1);
            call(DxRnd__DoPostProcess,Post,rnd);
            f(rect+8,64);f(rect+12,64);
            for(U j=0;j<8;++j)fill(i&1?red:blue);
            f(rect+8,width);f(rect+12,height);
            call(DxRnd__Present,Present,rnd);
            queueScene(2,0,0);
            expect(i&1?b:r,i&1?r:b);
            expect(i&1?b:r,i&1?b:r);
        }
        assert(SceneGpuActive());
        std::puts("PASS GPU world and HUD ranges, blank post and queued draw reuse");
    }
    std::puts(streamingGpu?"PASS GPU venue visible on first complete post":
                           "PASS serial software venue refresh cadence");
    activeBackdrop=MenuBackdrop("lose_screen");
    queueScene(7,red,0);expect(r,r);
    std::puts("PASS live stage HUD, bounded scene refresh, held transition and exit");
    mixerPoll=+[]{};
    activeBackdrop=MenuBackdrop("game_screen");
    queueScene(1,red,0);expect(r,r);
    queueScene(2,0,blue);expect(r,b);
    // Exercise both pulses of a TU5 world/post pair. An incomplete panel
    // holds the last full picture. Full panels update on the world tick.
    queueScene(1,red,0);expect(r,b);
    queueScene(2,0,red);expect(r,r);
    fill(red);
    put(rnd+0x16c,1);
    call(DxRnd__DoPostProcess,Post,rnd);
    f(rect+8,64);f(rect+12,64);
    for(int i=0;i<8;++i)fill(blue);
    f(rect+8,width);f(rect+12,height);
    call(DxRnd__Present,Present,rnd);
    expect(r,b);
    activeBackdrop=Backdrop::off;
    // The full-pass mock emits a red fill before the new blue corner.
    queueScene(7,blue,blue);expect(r,b);
    queueScene(7,red,0);expect(r,r);
    mixerPoll=nullptr;
    std::puts("PASS threaded venue, current track on world tick, no stale stage on exit");
    assert(MenuBackdrop("song_select_screen")==Backdrop::library);
    assert(MenuBackdrop("part_difficulty_screen")==Backdrop::instruments);
    assert(MenuBackdrop("preloading_screen")==Backdrop::off);
    assert(MenuScenery(Backdrop::instruments,true,512,512));
    assert(!MenuScenery(Backdrop::instruments,false,512,512));
    assert(!MenuScenery(Backdrop::instruments,true,1280,720));
    assert(MenuScenery(Backdrop::library,true,640,360));
    assert(!MenuScenery(Backdrop::library,false,640,360));
    assert(!MenuScenery(Backdrop::library,true,1280,720));
    assert(!MenuScenery(Backdrop::title,true,640,360));
    assert(!MenuScenery(Backdrop::library,true,0,0));
    assert(MenuBackdrop("splash_screen")!=MenuBackdrop("main_hub_screen"));
    fastMenus=false;
    assert(MenuBackdrop("part_difficulty_screen")==Backdrop::off);
    assert(!MenuScenery(MenuBackdrop("song_select_screen"),true,640,360));
    assert(MenuBackdrop("song_select_screen")==Backdrop::off);
    assert(MenuBackdrop("splash_screen")==Backdrop::off);
    assert(MenuBackdrop("main_hub_screen")==Backdrop::off);
    queueScene(1,blue,0);
    queueScene(2,0,0);
    expect(r,r);
    expect(b,b);
    fastMenus=true;
    UnbindScene();
    assert(activeBackdrop==Backdrop::off && !expandedCaptureCaches && !SceneGpuActive());
    std::puts("PASS menu still, fresh overlay, blank post, repeat and return to full rendering");

    // Repeat the console's peak queue depth, then run the guest's timeout
    // path at each depth. Only actual presents may consume a capture.
    presented=0;
    movieTest=true;
    assert(BindScene(arena) && BindRing(arena,*mmio,{PresentScene,nullptr}));
    ctx.r3.u64=ring;
    ctx.r4.u64=9;
    __imp__VdInitializeRingBuffer(ctx,expectedBase);
    ctx.r3.u64=wb;
    ctx.r4.u64=6;
    __imp__VdEnableRingBufferRPtrWriteBack(ctx,expectedBase);
    U cursor=0;
    auto flip=[&](bool timeout,U color=0){
        expectedCenter=expectedCorner=color;
        const U before=presented;
        ctx.r1.u64=stack;
        ctx.r3.u64=0xc0000000u+ring+cursor*4;
        ctx.r4.u64=stack+0x100;
        ctx.r8.u64=stack+0x120;
        ctx.r9.u64=stack+0x124;
        ctx.r10.u64=stack+0x128;
        ctx.lr=0x82865f00;
        put(stack+472,timeout?0x8286c628:0x827398b8);
        __imp__VdSwap(ctx,expectedBase);
        cursor=(cursor+64)%1024;
        assert(mmio->CheckStore(wptr,cursor));
        assert(readback()==cursor && presented==before+!timeout);
    };
    queueMovie(81,240,90);
    queueMovie(41,110,240);
    flip(true);
    flip(false,0xff0000ff);
    flip(true);
    flip(false,0xffff0001);
    flip(true);
    movieTest=false;
    for(U i=0;i<7;++i){
        fill(red);
        if(!i)flip(true); // leave the unsealed draw list intact
        call(DxRnd__Present,Present,rnd);
        flip(false,r);
    }
    for(U i=0;i<12;++i){
        call(DxRnd__Present,Present,rnd);
        flip(false,0);
    }
    flip(true);
    fill(blue);
    assert(!PresentScene(swap)); // unrelated unpaired swaps still fail
    call(DxRnd__Present,Present,rnd);
    flip(false,b);
    assert(presented==22);
    UnbindRing();
    UnbindScene();
    // The guest can reject this triangle despite a valid material. Draw
    // only when the original path selects one or more shader passes.
    assert(BindScene(arena));
    outputRect={0,0,1280,720};
    postTest=true;
    put(mesh+0xf8,mat);
    put(multi+0x2c,mesh);
    constexpr U node=multi+0x60,head=multi+0x30;
    put(head,node);put(head+4,node);put(node,head);put(node+4,head);
    for(U i=0;i<4;++i)f(node+8+i*20,1);
    put(mat+0x94,0);
    *arena.Translate(mat+0x9a,1)=1;
    call(DxCam__Select,DxCam,cam);
    expectedCorner=r;
    // No back buffer yet. Direct calls outside captures still run.
    packet(rex_sub_82863B70, User,0x82733ab4,expectedBase,false);
    fill(red);
    call(DxRnd__Present,Present,rnd);
    // The sealed frame has not yet been presented.
    packet(rex_sub_82863B70,User,0x82733ab4,expectedBase,false);
    expectedCenter=r;
    assert(PresentScene(swap));
    packet(rex_sub_828644C0,Indexed,0x82737f18,expectedBase,false);
    packet(rex_sub_828640D0,Batch,0x8273f5d4,expectedBase,false);
    // Wrong arena and the two point-test callers must fall through.
    packet(rex_sub_82863B70,User,0x82733ab4,expectedBase+8,false);
    for(U origin:{0x8273d444u,0x8273d570u,0x827333b0u,0x8273bac4u,0x82732d8cu})
        packet(rex_sub_82863B70,User,origin,expectedBase,false);
    fastMenus=false;
    packet(rex_sub_82863B70,User,0x82733ab4,expectedBase,false);
    fastMenus=true;
    call(DxTex__MakeDrawTarget,Make,target);
    packet(rex_sub_82863B70,User,0x82733ab4,expectedBase,false);
    call(DxTex__FinishDrawTarget,Finish,target);
    U count=forwarded[User];emitPost=true;
    call(DxRnd__DoPostProcess,Post,rnd);
    assert(forwarded[User]==count+1);
    emitPost=false;testingEmit=true;
    fill(red);
    call(DxMesh__DrawShowing,Showing,mesh);
    expectedCenter=0x00ff00;
    call(DxRnd__Present,Present,rnd);
    assert(PresentScene(swap));
    assert(skipped[Indexed]==1 && skipped[User]==1 && !skipped[Batch]);
    for(U n:{0u,1u,2u}){
        expectedCenter=n?0x00ff00:r;
        selects=n;
        fill(red);
        ctx.r3.u64=multi;
        DxMultiMesh__DrawShowing(ctx,expectedBase);
        assert(ctx.r3.u32==789);
        call(DxRnd__Present,Present,rnd);
        assert(PresentScene(swap));
    }
    UnbindScene();
    assert(skipped[Indexed]==1 && skipped[Batch]==3 && skipped[User]==4);
    packet(rex_sub_82863B70,User,0x82733ab4,expectedBase,false);
    std::puts("PASS emission restrictions, post, targets, fallback, regular mesh, batch, query and frame timing");
    std::puts("PASS late worker, repeat at depths 2/1/0, unsealed capture, long fade, clear, recovery");
    std::puts("PASS startup clear, 23 hooks, restart cadence, uncompressed outfits, nested targets, red quad, green mesh, VdSwap/MMIO, stale frame rejected, delayed movie swaps, black frame and transition, alternating world/post frames with fresh overlays");
}
