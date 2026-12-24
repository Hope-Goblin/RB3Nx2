// SPDX-License-Identifier: GPL-2.0-only
// NX2 adaptation of slopband3 scene_capture.cpp. Intercept the same game
// functions on both architectures. Fast menus can omit hidden world draws.
#include "scene.h"
#include "stage_draw.h"
#include "stage_light.h"
#include "../log_writer.h"
#include "../microphone.h"
#ifdef BAND3_NX2_FULL_HOST
#include "stage_constants.h"
#endif
#include "stage_rate.h"
#include "wait_stats.h"
#include "../gpu/track_motion.h"
#include "display_rect.h"
#include "menu_load.h"
#include "menu_backdrop.h"
#include "menu_motion.h"
#include "draw_rect.h"
#include "draw_particles.h"
#include "worker_hooks.h"
#include "raster_worker.h"
#include "venue_render.h"
#ifdef BAND3_NX2_VK
#include "../gpu/vulkan.h"
#include "../gpu/display.h"
#include "highway.h"
#endif
#include "progress.h"
#include "song_clock.h"
#include "../scanout.h"
#include <chrono>
#include <bit>
#include <cstring>
#include <array>
#include "draw_mesh.h"
#include "../guestmem/arena.h"
#include "../startup_log.h"
#include "src/Render/soft_raster.h"
#include "src/Render/gamma_ramp.h"
#include "src/Render/frame_compose.h"
#include "src/Render/post_model.h"
#include "src/Render/sync_gpu/sync_cp.h"
#include <rex/ppc/context.h>
#include <memory>
#include <algorithm>
#include <deque>
#include <utility>
#include <stdexcept>
#include <vector>

extern "C" bool band3_present_frame(const uint32_t*,uint32_t,uint32_t);
REX_EXTERN(__imp__RndCam__Select);
REX_EXTERN(__imp__DxCam__Select);
REX_EXTERN(__imp__RndShader__SelectConfig);
REX_EXTERN(__imp__DxMesh__DrawShowing);
REX_EXTERN(__imp__DxMesh__SetTransforms);
REX_EXTERN(__imp__NgMat__SetRegularShaderConst);
REX_EXTERN(__imp__DxParticleSys__DrawParticles);
REX_EXTERN(__imp__NgLight__RenderShadows);
REX_EXTERN(__imp__RndShadowMap__PrepShadow);
REX_EXTERN(__imp__RndVelocityBuffer__Draw);
REX_EXTERN(__imp__RndTexBlender__DrawShowing);
REX_EXTERN(__imp__NgSpotlightDrawer__RenderScene);
REX_EXTERN(__imp__RndSoftParticleBuffer__DoPost);
REX_EXTERN(__imp__NgPostProc__DoBloom);
REX_EXTERN(__imp__NgDOFProc__DoPost);
REX_EXTERN(ObjPtrList_CharWeightSetter_ObjectDir__clear);
REX_EXTERN(RndTransformable__WorldXfm_Force);
REX_EXTERN(__imp__RndParticleSys__MoveParticles);
REX_EXTERN(__imp__TrackDir__DrawShowing);
REX_EXTERN(__imp__GemTrack__Hit);
REX_EXTERN(__imp__GemTrack__Miss);
REX_EXTERN(__imp__DxMultiMesh__DrawShowing);
REX_EXTERN(__imp__DxMesh__DrawFaces);
REX_EXTERN(__imp__DxTex__MakeDrawTarget);
REX_EXTERN(__imp__OutfitConfig__MatSwap__Compose);
REX_EXTERN(__imp__DxTex__FinishDrawTarget);
REX_EXTERN(__imp__DxRnd__DrawRect_82733538);
REX_EXTERN(__imp__DxRnd__Present);
REX_EXTERN(__imp__DxRnd__DoPostProcess);
REX_EXTERN(__imp__ProcCounter__ProcCommands);
#ifdef __SWITCH2__
extern "C" bool band3_poll_display();
extern "C" bool band3_present_scaled(const uint32_t*,uint32_t,uint32_t,band3::nx2::DisplayRect,band3::nx2::MenuLoad);
#endif
namespace band3::nx2 {
#if defined(BAND3_NX2_VK) && defined(__SWITCH2__)
namespace { gpu::Renderer consoleGpu; }
extern "C" const GpuDisplay* band3_try_display(){
    std::error_code ec;
    if(std::filesystem::exists(startupLog.path.parent_path()/"cpu-only.flag",ec) || ec){
        startupLog.note("Vulkan disabled before startup by cpu-only.flag or filesystem error");
        return nullptr;
    }
    if(!consoleGpu.start([](const char* line){startupLog.note(line);},nullptr))return nullptr;
    static const GpuDisplay display{
        [](const uint32_t* data,uint32_t w,uint32_t h,DisplayRect rect){
            return consoleGpu.present(data,w,h,rect.x,rect.y,rect.width,rect.height);
        },
        []{consoleGpu.close();}
    };
    return &display;
}
#endif
namespace {
// DxRnd::Present can dispatch the swap to a graphics worker. Capture at
// that producer boundary so one late GPU submission cannot consume several
// movie frames and leave the subsequent swaps without any draws.
struct SubmittedFrame {
    render::FrameCapture capture;
    gpu::TrackMotion motion;
    std::shared_ptr<const render::Texture> movie;
    DisplayRect rect;
    unsigned missed{},missedWorld{};
    bool trimmed{};
    bool track{};
    uint32_t promoted{};
    Backdrop menu{};
    unsigned serial{};
};
struct State{
    LogWriter logWriter;
    guestmem::Arena& arena;
    render::FrameCapture frame{};
    gpu::TrackMotion motion;
    gpu::TrackSelection* selecting{};
    std::shared_ptr<render::FrameCapture> world;
    render::post::PostHistory history;
    bool worldHasMovie=false;
    Backdrop reportedMovie{};
    Backdrop worldMenu{};
    uint64_t swaps=0,composites=0,stills=0;
    uint64_t completedOverlay=0;
    uint64_t heldPost=0,loadRepeats=0;
    MenuRefresh loadRefresh;
    StageCadence stageCadence;
    StageRate stageRate;
    uint32_t promoteCmd{};
    bool forceVenue=false;
    uint64_t promotedWorlds{},extraWorlds{};
    uint64_t stageRefreshes=0,stageOverlays=0;
    // Member order matters. The worker drains its last job before the
    // render snapshot, pixel buffer and mesh owners are destroyed.
    VenueRender venue;
#ifdef BAND3_NX2_VK
#ifdef __SWITCH2__
    gpu::Renderer& gpu=consoleGpu;
#else
    gpu::Renderer gpu;
#endif
    Highway highway;
    bool gpuImage=false,deviceOnly=false,gpuMenu=false;
    bool animateMenu=true,menuReady=false;
    uint64_t animatedMenus=0,menuWorldPanels=0,menuHudCount=0,menuWorldCount=0;
    uint32_t lastMenuHud=0;
    MenuMotion menuMotion;
    uint64_t partialMenus{};
    // A screen whose world cannot be captured returns to the compositor.
    uint32_t furMesh{};
    size_t furDraw{};
    uint64_t furLayers{};
    unsigned sceneSerial{},sceneFailures{},emptyPosts{};
    uint64_t emptyTotal{};
    bool sceneBlocked=false;
    uint64_t gpuComposites{};
    std::vector<uint32_t> blank;
    bool composedPixels=false;
    // The last picture was drawn whole and went straight to the display.
    bool fullOnDevice=false;
    uint64_t fullPictures=0;
    std::vector<uint32_t> nativePixels;
#endif
    RasterWorker renderer;
    RasterWorker foreground;
    bool testedForeground=false;
    uint64_t splitFrames=0;
    bool streaming=false,discardVenue=false,venueFailed=false;
    uint64_t venueJobs=0,venueUs=0,venueDone=0,trackWorld=0;
    size_t lastHud=0;
    bool track=false;
    uint64_t panelRecoveries=0,particleDraws=0,particles=0,particleMisses=0;
    uint64_t trackHits=0,trackMisses=0;
    bool testedRenderer=false;
    Backdrop frozen{}, trimmed{};
    uint32_t lastRnd=0;
    uint64_t heldWorlds=0,liveOverlays=0,omitted=0,outfitRequests=0;
    bool backgroundValid() const {
        return frozen!=Backdrop::off && history.picture_w==640 && history.picture_h==360 &&
            history.picture.size()==640*360 && pixels.size()==640*360;
    }
    // Only omit work on the producer thread for an already held background.
    // Check the title's actual world pass before the post and HUD boundary.
    bool omitWorldMesh(){
        if(frame.post_boundary!=render::FrameCapture::kNoPost || !pending.empty() ||
           activeBackdrop!=frozen || !backgroundValid() || !lastRnd)return false;
        if(trimmed!=Backdrop::off)return true;
#ifdef BAND3_NX2_VK
        if(gpuMenu && animateMenu && menuReady && gpu.active())return false;
#endif
        if(frozen==Backdrop::scene)return false;
        if(streaming && frozen==Backdrop::stage &&
           (!renderer.occupied() || renderer.ready()))return false;
        auto* rnd=arena.Translate(lastRnd,0x170);
        if(!rnd || render::sync_gpu::LoadBE32(rnd+0x16c)!=render::kProcWorld)return false;
        trimmed=frozen;
        return true;
    }
    std::deque<SubmittedFrame> pending;
    // Reuse the allocation only. Captured geometry, poses and texture
    // handles must all expire with their own submitted frame.
    std::vector<render::DrawItem> spareDraws;
    void releasePacket(){
        auto& draws=pending.front().capture.draws;
        if(draws.capacity()>spareDraws.capacity() && draws.capacity()<=1024){
            draws.clear();
            spareDraws.swap(draws);
        }
        pending.pop_front();
    }
    uint64_t sealed=0,delayed=0;
    size_t peakDepth=0;
    std::vector<uint32_t> pixels,black;
    ScanoutHistory scanout;
    uint64_t repeats=0;
#ifndef __SWITCH2__
    std::vector<uint32_t> display;
    ScanoutBlit blit;
#endif
    using Clock=std::chrono::steady_clock;
    uint64_t decodeNs=0,fastFrames=0,windowMovies=0;
    uint64_t renderNs=0,rasterFrames=0,renderSamples=0;
    Clock::time_point sampleStart{};
    // Measure fresh foreground presentation intervals. Count repeated
    // scanouts in the gap, never as a new sample. No per-draw clock reads.
    Clock::time_point lastFresh{};
    std::array<uint32_t,60> freshUs{};
    uint32_t longestWorld{},longestOther{};
    size_t freshCount=0;
    unsigned missed{},missedWorld{};
    void miss(){++skips;++missed;}
    uint32_t camera=0,mesh=0,material=0,target_depth=0;
    bool nativeMesh=false,stageOptimizations=true;
    StageLight lighting;
#ifdef BAND3_NX2_FULL_HOST
    bool compareRegular{};
    uint64_t regularSeen{},regularValid{},regularStable{},regularMatch{},regularStableMatch{};
#endif
    bool lightingWorld() const {
#ifdef BAND3_NX2_VK
        return lighting.enabled && (liveStage() || (gpuMenu && menuReady) || composesOnGpu()) &&
               !target_depth && !processing && gpu.active() &&
               frame.post_boundary==render::FrameCapture::kNoPost;
#else
        return false;
#endif
    }
    // The first complete picture of a screen comes from the GPU too. Later
    // world ticks then reuse the same lit materials without a change in
    // appearance or a software frame on the way in.
    bool composesOnGpu() const {
#ifdef BAND3_NX2_VK
        return fastMenus && gpu.active();
#else
        return false;
#endif
    }
    void shade(std::size_t first,uint32_t mat){
        if(lightingWorld())lighting.capture(arena,frame,first,mat);
#ifdef BAND3_NX2_VK
        // Meters, wipes and scrolling art on the track or a panel move their
        // texture rather than their mesh. They draw after the world.
        else if(gpu.active() && !target_depth && !processing &&
                frame.post_boundary!=render::FrameCapture::kNoPost)lighting.transform(arena,frame,first,mat);
#endif
    }
    // Neon, lamps, screens and the light of a held fret.
    void glow(std::size_t first,uint32_t mat){
        const auto n=CaptureGlow(arena,frame,mat,first);
        if(!n)return;
        glows+=n;
        const auto at=frame.draws.size()-n;
#ifdef BAND3_NX2_VK
        // Scrolling signs move this map with the other one.
        if(gpu.active() && !target_depth && !processing)lighting.transform(arena,frame,at,mat);
#endif
    }
    uint64_t glows=0;
    uint32_t nativeSelection=0;
    uint64_t shaderSaves=0,stateSaves=0,instanceSaves=0;
    uint64_t palettes{},constants{},facePackets{};
    bool liveStage() const {
        return stageOptimizations && streaming && frozen==Backdrop::stage &&
               activeBackdrop==Backdrop::stage && !target_depth && !processing;
    }
    bool nativeDraw() const {
#ifdef BAND3_NX2_VK
        if(stageOptimizations && gpuMenu && frozen==activeBackdrop && !target_depth &&
           !processing && gpu.active() && backgroundValid())return true;
#endif
        return liveStage();
    }
    // Offscreen passes whose results only the title's own shaders sample.
    std::array<uint64_t,4> unseen{};   // shadow lights, self shadows, velocity, post buffers
    // Between two pictures and in post processing, unlike skipsUnseen().
    bool skipsPost() const {
#ifdef BAND3_NX2_VK
        return stageOptimizations && !unseenOff && !target_depth && gpu.active() && lighting.enabled &&
               frozen==activeBackdrop && ((streaming && frozen==Backdrop::stage) || (gpuMenu && backgroundValid()));
#else
        return false;
#endif
    }
    bool unseenOff=false;
    bool skipsUnseen() const {
#ifdef BAND3_NX2_VK
        return !unseenOff && gpu.active() && lighting.enabled && nativeDraw();
#else
        return false;
#endif
    }
    uint32_t outfitTarget=0;
    struct Batch {uint32_t object{},material{},passes{};} batch;
    uint64_t instances=0,batchMisses=0;
    void captureBatch(){
        if(!batch.object || target_depth || processing)return;
        const size_t before=frame.draws.size();
        if(!CaptureMultiMesh(arena,frame,batch.object,batch.material,camera)){
            ++batchMisses;
            return;
        }
        const auto n=frame.draws.size()-before;
        if(n){shade(before,batch.material);glow(before,batch.material);}
        instances+=n;
        submitted+=n;
        if(n && batch.passes>1)++frame.later_passes;
    }
    uint64_t frames=0,skips=0,submitted=0,clears=0;
    std::array<uint32_t,64> targets{};
    render::DrawItem movie;
    uint32_t movieTarget{};
    bool loggedTransition=false,loggedGap=false;
    bool processing=false;
    bool transition=false;
    // A converted movie is opaque. Directly present it only when the whole
    // composition is one untinted fullscreen quad with identity UVs.
    static const uint32_t* fullMovie(const render::FrameCapture& frame,
                                     const std::shared_ptr<const render::Texture>& movie){
        if(!movie || movie->width!=1280 || movie->height!=720)return nullptr;
        const uint32_t* result=nullptr;
        for(const auto& d:frame.draws){
            if(!render::DrawnToBackBuffer(d))continue;
            if(result || d.tex!=movie || d.rect_shader!=6 || !d.geom ||
               d.geom->verts.size()!=4 || d.z_mode!=0 || (d.blend!=3 && d.blend!=1))return nullptr;
            for(unsigned i=0;i<4;++i){
                const auto& v=d.geom->verts[i];
                const float x=i==1 || i==2?1.f:0.f,y=i>=2?1.f:0.f;
                if(v.pos[0]!=2*x-1 || v.pos[1]!=1-2*y || v.uv[0]!=x || v.uv[1]!=y ||
                   v.color!=0xffffffffu)return nullptr;
            }
            result=movie->rgba.data();
        }
        return result;
    }
    uint64_t movieFrames{},movieCopies{};
    explicit State(guestmem::Arena& a):arena(a){}
    bool decode(uint32_t mat){
        auto* m=arena.Translate(mat,0xf8);
        if(!m)return false;
        const auto begin=Clock::now();
        render::DrawItem y;
        y.rect_shader=render::kMovieShader;
        if(!DecodeMoviePlanes(arena,frame,render::sync_gpu::LoadBE32(m+0x94),
                               render::sync_gpu::LoadBE32(m+0xf4),render::sync_gpu::LoadBE32(m+0xe8),y))return false;
        decodeNs+=std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-begin).count();
        ++windowMovies;
        movie=std::move(y);
        if(!movieFrames++){
            progress.firstMovie();
            startupLog.note("Decoded title movie planes "+std::to_string(movie.tex->width)+
                "x"+std::to_string(movie.tex->height)+progress.mark("first_movie"));
        }
        return true;
    }
};
std::unique_ptr<State> view;
State& scene(uint8_t* base){
    if(!view || view->arena.Base()!=base)throw std::runtime_error("Invalid scene binding");
    return *view;
}
}
bool BindScene(guestmem::Arena& arena){
    if(view || !arena.Base())return false;
    activeBackdrop=Backdrop::off;
    ResetSongInput();
    ResetMenuLoad();
#ifdef BAND3_NX2_FULL_HOST
    fastMenus=std::getenv("NX2_TEST_ANIMATED")==nullptr;
    tapStrum=std::getenv("NX2_TEST_MANUAL_STRUM")==nullptr;
    SetMicrophone(std::getenv("NX2_TEST_MIC")!=nullptr);
#endif
    startupLog.note(fastMenus?"Menu graphics fast":"Menu graphics animated");
    view=std::make_unique<State>(arena);
    if(!view->logWriter.start())startupLog.note("No log writer. Reports are written by the title");
#if defined(_WIN32) && defined(BAND3_NX2_FULL_HOST)
#ifdef BAND3_NX2_VK
    view->animateMenu=std::getenv("NX2_TEST_HELD_MENU")==nullptr;
#endif
    if(const auto* flag=std::getenv("NX2_TEST_FULL_VENUE"))
        view->forceVenue=!std::strcmp(flag,"1");
#endif
#ifdef BAND3_NX2_FULL_HOST
    view->stageOptimizations=!std::getenv("NX2_TEST_LEGACY_MESH");
    view->unseenOff=std::getenv("NX2_TEST_KEEP_UNSEEN")!=nullptr;
#endif
#ifdef BAND3_NX2_VK
#ifdef __SWITCH2__
    // Preflight ran before opening either the CPU display or guest memory.
    // Never try to open a second GPU client while a framebuffer is live.
    view->gpu.checkpoint(MixerCheckpoint);
    startupLog.note(view->gpu.active()?"Vulkan display online":"Software display selected");
#else
    // Initialise on the owner thread before the title starts playing audio.
    // A flag next to the executable permits recovery even if a driver faults.
    std::error_code ec;
    bool enable=fastMenus && !std::filesystem::exists(startupLog.path.parent_path()/"cpu-only.flag",ec) && !ec;
#ifdef BAND3_NX2_FULL_HOST
    enable=enable && std::getenv("NX2_TEST_VK");
#endif
    if(enable)view->gpu.start([](const char* line){startupLog.note(line);},MixerCheckpoint);
    else startupLog.note("Vulkan off. Software renderer selected");
#endif
    std::error_code flagError;
    view->highway.enabled=fastMenus && view->gpu.active() &&
        !std::filesystem::exists(startupLog.path.parent_path()/"native-track.flag",flagError) && !flagError;
#ifdef BAND3_NX2_FULL_HOST
    if(std::getenv("NX2_TEST_NATIVE_TRACK"))view->highway.enabled=false;
    view->highway.trace=std::getenv("NX2_TEST_TRACK_CLOCK")!=nullptr;
#endif
    if(view->highway.enabled)startupLog.note("Highway camera pacing enabled, target 60 Hz");
    std::error_code lightError;
    view->lighting.enabled=fastMenus && view->gpu.active() &&
        !std::filesystem::exists(startupLog.path.parent_path()/"unlit.flag",lightError) && !lightError;
#ifdef BAND3_NX2_FULL_HOST
    if(std::getenv("NX2_TEST_UNLIT"))view->lighting.enabled=false;
    view->compareRegular=std::getenv("NX2_TEST_COMPARE_REGULAR")!=nullptr;
#endif
#endif
    expandedCaptureCaches=fastMenus;
    TrackCaptureFrame(view->frame);
    return true;
}
bool SceneGpuActive() noexcept {
#ifdef BAND3_NX2_VK
    return view && view->gpu.active();
#else
    return false;
#endif
}
void UnbindScene() noexcept {
#ifdef BAND3_NX2_VK
    if(view)view->highway.finish();
#endif
    activeBackdrop=Backdrop::off;
    ResetSongInput();
    ResetMenuLoad();
    if(view && (view->submitted || view->skips)){
        try{startupLog.note("Rendered frames "+std::to_string(view->frames)+", captured draws "+
          std::to_string(view->submitted)+", unsupported draws "+std::to_string(view->skips)+
          ", decoded movie frames "+std::to_string(view->movieFrames)+", movie draws "+std::to_string(view->movieCopies));
            startupLog.note("DxRnd presents "+std::to_string(view->sealed)+", queued behind a prior frame "+
                std::to_string(view->delayed)+", peak depth "+std::to_string(view->peakDepth)+
                ", outstanding "+std::to_string(view->pending.size()));
            startupLog.note("Composed "+std::to_string(view->composites)+" alternating 3D frames");
            startupLog.note("Menu stills, held "+std::to_string(view->heldWorlds)+
                " world swaps, fresh overlays "+std::to_string(view->liveOverlays)+
                ", omitted meshes "+std::to_string(view->omitted));
            if(view->loadRepeats)startupLog.note("Reused "+std::to_string(view->loadRepeats)+" menu loading frames");
            const auto c=GetDiffuseCacheStats();
            startupLog.note("Texture reuse "+std::to_string(c.hits)+" hits, "+std::to_string(c.misses)+" misses");
        }catch(...){}
    }
#if defined(__SWITCH2__) && defined(BAND3_NX2_VK)
    consoleGpu.checkpoint(nullptr);
    consoleGpu.resetWorld();
#endif
    view.reset();
    ClearPackedMeshCache();
    ClearDiffuseCache();
}
REX_EXTERN(ProcCounter__ProcCommands){
    const auto counter=ctx.r3.u32;
    const auto caller=ctx.lr;
    __imp__ProcCounter__ProcCommands(ctx,base);
    if(!view || view->arena.Base()!=base || caller!=0x824132cc)return;
    auto& s=*view;
    s.promoteCmd=0;
    // Rnd::BeginDrawing passes its inline counter. TU5 SetEmulateFPS
    // just wrote the rounded rate at +16 and period/fraction at +8/+12.
    if(!s.liveStage() || !SceneGpuActive() || !StageChords() ||
       !s.lastRnd || counter!=s.lastRnd+0x154 || PendingMenu(s.arena)!=MenuLoad::none){
        s.stageRate.suspend();
        return;
    }
    const auto* c=s.arena.Translate(counter,21);
    const bool paired=c && !c[0] && !c[20] && MenuWord(c+16)==30 &&
                      MenuWord(c+8)==2 && !MenuWord(c+12);
    if(s.stageRate.promote(ctx.r3.u32,SongClockMs(s.arena).value_or(-1),paired,s.forceVenue)){
        s.promoteCmd=ctx.r3.u32;
        ctx.r3.u64=7;
    }
}
REX_EXTERN(DxRnd__DoPostProcess){
    auto& s=scene(base);
    auto& f=s.frame;
    // Same boundary as slopband3's desktop capture. The game may render
    // the scene on one tick and run only post-processing and UI on the next.
    if(f.post_boundary==render::FrameCapture::kNoPost){
        auto* rnd=s.arena.Translate(ctx.r3.u32,0x170);
        if(!rnd)throw std::runtime_error("Missing Rnd post-process state");
        f.post_boundary=uint32_t(f.draws.size());
        s.missedWorld=s.missed;
        f.proc_cmds=render::sync_gpu::LoadBE32(rnd+0x16c);
        // The title polls and draws the whole band on promoted ticks.
        // Keep the native world/HUD boundary for Vulkan without changing
        // any natural full frames or the title's command in guest memory.
        if(s.promoteCmd && f.proc_cmds==7 && ctx.r3.u32==s.lastRnd)
            f.proc_cmds=render::kProcWorld;
        else s.promoteCmd=0;
        if(s.streaming && activeBackdrop==Backdrop::stage)BeginTrackOverlay(f);
#ifdef BAND3_NX2_VK
        // An album cover and the live scene can exceed the texture half of
        // the capture pool together. Only let the trailing controls borrow
        // idle geometry space, within the same bounds as a highway overlay.
        if(s.gpuMenu && s.animateMenu && s.menuReady && s.frozen==activeBackdrop)
            BeginTrackOverlay(f);
#endif
        s.lastRnd=ctx.r3.u32;
    }
    // The native rasterizer resolves the scene at this boundary. Blits
    // inside the guest's post pass target intermediate scratch surfaces.
    // They must not be placed on the back buffer as UI rectangles.
    struct Processing {
        bool& flag;bool before;
        explicit Processing(bool& f):flag(f),before(std::exchange(f,true)){}
        ~Processing(){flag=before;}
    } scope(s.processing);
    __imp__DxRnd__DoPostProcess(ctx,base);
}
REX_EXTERN(DxRnd__Present){
    MixerCheckpoint();
    auto& s=scene(base);
    if(s.target_depth)throw std::runtime_error("Present with a render target still open");
    if(s.pending.size()>=4)throw std::runtime_error("GPU presentation queue exceeded four frames");
    if(!s.pending.empty())++s.delayed;
    // The title chooses its own background, usually black. Without it the
    // renderers show their gray placeholder behind loading tips and sets
    // that do not fill the picture.
    if(const auto* rnd=s.arena.Translate(ctx.r3.u32,0x3c)){
        std::array<float,4> color{};
        for(unsigned i=0;i<4;++i)color[i]=std::bit_cast<float>(render::sync_gpu::LoadBE32(rnd+0x2c+4*i));
        if(std::all_of(color.begin(),color.end(),[](float v){return std::isfinite(v);})){
            s.frame.has_clear_color=1;
            std::copy(color.begin(),color.end(),s.frame.clear_color);
        }
    }
    // Seal first. The original can either submit immediately or yield to
    // the worker that issues VdSwap and writes the command pointer later.
    auto& packet=s.pending.emplace_back();
    packet.capture=std::exchange(s.frame,{});
    s.frame.draws.swap(s.spareDraws);
    TrackCaptureFrame(s.frame);
    packet.track=std::exchange(s.track,false);
    packet.motion=std::exchange(s.motion,{});
    packet.promoted=std::exchange(s.promoteCmd,0u);
    packet.rect=outputRect;
    packet.missed=std::exchange(s.missed,0u);
    packet.missedWorld=std::exchange(s.missedWorld,0u);
    packet.menu=s.trimmed!=Backdrop::off?s.trimmed:activeBackdrop;
    packet.serial=backdropSerial;
    packet.trimmed=s.trimmed!=Backdrop::off;
    s.trimmed=Backdrop::off;
    packet.movie=s.movie.tex;
    s.furMesh=0;
    ++s.sealed;
    s.peakDepth=std::max(s.peakDepth,s.pending.size());
    __imp__DxRnd__Present(ctx,base);
}
bool PresentScene(const render::sync_gpu::SwapPacket& swap){
    if(!view || swap.magic!=0x53574150 || !swap.width || !swap.height)return false;
    auto& s=*view;
#ifdef BAND3_NX2_VK
    s.highway.finish();
    bool highwayFrame=false;
#endif
    // After the first seal only DxRnd::Present owns the open draw list.
    // A validated worker repeat has already been handled in the ring.
    if(s.pending.empty() && s.sealed){
        startupLog.note("Unexpected unpaired display request after "+std::to_string(s.sealed)+" game presents");
        return false;
    }
    if(s.pending.empty() && s.target_depth){
        startupLog.note("Swap stopped with a render target still open");
        return false;
    }
    // Early swap-chain clears precede the first DxRnd::Present. The
    // standalone software renderer can also be driven directly.
    const bool queued=!s.pending.empty();
    auto& motion=queued?s.pending.front().motion:s.motion;
    const unsigned missed=queued?s.pending.front().missed:s.missed;
    auto& raw=queued?s.pending.front().capture:s.frame;
    const auto& movie=queued?s.pending.front().movie:s.movie.tex;
    const auto rect=queued?s.pending.front().rect:outputRect;
    // Use the monotonic presentation number. The guest swap index can
    // alternate between the same two buffers for thousands of frames.
    raw.game_frame=++s.swaps;
    ++waitStats.frames;
    raw.frame=s.frames;
    const auto menu=queued?s.pending.front().menu:activeBackdrop;
    const auto kind=render::KindOf(raw);
#ifdef BAND3_NX2_FULL_HOST
    if(menu==Backdrop::stage && std::getenv("NX2_TEST_TRACK_CLOCK")){
        const auto& m=motion;
        const auto now=State::Clock::now().time_since_epoch();
        std::printf("TrackSample %llu %lld %d %d %u %u %zu %u %d\n",
            (unsigned long long)s.swaps,(long long)std::chrono::duration_cast<std::chrono::microseconds>(now).count(),
            m.songMs,SongClockMs(s.arena).value_or(-1),raw.proc_cmds,raw.post_boundary,raw.draws.size(),m.count,int(m.invalid));
        for(unsigned i=0;i<m.count;++i){
            const auto& r=m.ranges[i];
            if(r.end>raw.draws.size())continue;
            const auto& d=raw.draws[r.begin];
            std::printf("TrackGroup %u %zu %zu %08x %08x %.6f %.6f %.6f %.6f %.6f\n",i,
                r.begin,r.end,r.camera,d.cam,r.speed,d.view_proj.m[3][1],d.view_proj.m[1][1],
                d.view_proj.m[3][3],d.view_proj.m[1][3]);
        }
    }
#endif
    const auto promoted=queued?s.pending.front().promoted:0u;
    const bool alternating=kind==render::FrameKind::kWorld || kind==render::FrameKind::kPost;
    bool hasMovie=false;
    if(movie)for(size_t i=0;i<raw.draws.size();++i){
        if(raw.draws[i].tex!=movie)continue;
        const bool before=kind==render::FrameKind::kWorld && i<raw.post_boundary &&
                          raw.post_boundary<=raw.draws.size();
        if((menu==Backdrop::library || menu==Backdrop::instruments) && s.reportedMovie!=menu){
            startupLog.note(std::string(menu==Backdrop::library?"Library movie ":"Instrument movie ")+std::to_string(movie->width)+"x"+
                std::to_string(movie->height)+(before?" in background":" outside background"));
            s.reportedMovie=menu;
        }
        if(!MenuScenery(menu,before,movie->width,movie->height))hasMovie=true;
    }
    const bool stageBetween=s.streaming && menu==Backdrop::stage && kind==render::FrameKind::kBetween;
    const auto loading=PendingMenu(s.arena);
    if(menu!=s.frozen || (!alternating && !stageBetween) || hasMovie)s.frozen=Backdrop::off;
#ifdef BAND3_NX2_VK
    if(menu==Backdrop::scene){
        const auto serial=queued?s.pending.front().serial:backdropSerial;
        if(serial!=s.sceneSerial){
            s.sceneSerial=serial;s.sceneFailures=0;s.sceneBlocked=false;
            s.frozen=Backdrop::off;
        }
        if(s.sceneBlocked || loading!=MenuLoad::none || !s.gpu.active())s.frozen=Backdrop::off;
    }
#endif
    const bool still=s.backgroundValid();
#ifdef BAND3_NX2_VK
    const bool gpuMenu=still && MenuGpuEligible(menu) && s.gpu.active();
    if(!still || s.gpuMenu!=gpuMenu){
        if(s.streaming || s.gpuMenu)s.gpu.resetWorld();
        s.gpuImage=s.deviceOnly=false;
        s.menuReady=false;
        s.lastMenuHud=0;
        s.menuMotion={};
    }
    s.gpuMenu=gpuMenu;
#endif
    if(!still || menu!=Backdrop::stage){
        s.streaming=false;
        s.discardVenue=s.renderer.occupied();
        s.lastHud=0;
    }
    if(s.renderer.ready()){
        try{
            if(s.renderer.collect() && s.streaming && !s.discardVenue){
                ++s.venueDone;
                s.venueUs+=s.venue.elapsedUs;
                if(s.venue.resolve(s.history.picture))++s.stageRefreshes;
            }
        }catch(const std::exception&){
            s.venueFailed=true;
            s.streaming=false;
            startupLog.note("Venue worker failed. Using paired rendering");
        }
    }
    bool holdWorld=still && kind==render::FrameKind::kWorld;
    bool liveMenu=still && kind==render::FrameKind::kPost;
    if(fastMenus && IsLoadingMenu(loading) && loading!=menuTiming.menu)PrepareMenuAudio();
    ObserveMenuLoad(loading,s.swaps,s.arena);
    // The NX2 hooks filter out offscreen geometry, leaving one contiguous
    // back-buffer pass. ComposeFrame copies only draws recorded by a pass.
    if(render::ProcKnown(raw) && !raw.draws.empty() && raw.passes.empty()){
        auto& pass=raw.passes.emplace_back();
        pass.first_draw=0;
        pass.draw_count=uint32_t(raw.draws.size());
    }
    std::shared_ptr<render::FrameCapture> ready;
#ifdef BAND3_NX2_VK
    if(s.gpuMenu){
        s.menuReady=loading==MenuLoad::none && !hasMovie && MenuWorldAnimated(menu);
        const auto boundary=raw.post_boundary;
        const uint32_t hud=boundary<=raw.draws.size()?uint32_t(raw.draws.size()-boundary):0;
        if(!s.menuReady){s.lastMenuHud=0;s.menuMotion={};}
        else if(liveMenu)s.lastMenuHud=missed?0:hud;
        if(holdWorld){
            ++s.menuWorldCount;
            s.menuHudCount+=hud;
            // World ticks can already carry the complete menu. Use it
            // immediately when it agrees with the last clean post. A bare
            // world stays queued for the next post to supply the labels.
            const bool trimmed=queued?s.pending.front().trimmed:s.trimmed!=Backdrop::off;
            const unsigned missedWorld=queued?s.pending.front().missedWorld:s.missedWorld;
            if(s.animateMenu && s.menuReady){
                const bool packed=!trimmed && VenueRender::canSplit(raw) &&
                    (menu==Backdrop::scene || s.menuMotion.background(boundary,missedWorld)) && s.gpu.world(raw);
                if(packed){
                    ++s.animatedMenus;
                    if(missedWorld)++s.partialMenus;
                    s.sceneFailures=0;
                }else if(menu==Backdrop::scene && ++s.sceneFailures>=4){
                    s.sceneBlocked=true;
                    startupLog.note("Scene stays on the compositor, "+std::to_string(boundary)+" world draws");
                }
                // The title logo can be absent from a world draw even
                // when other labels match the previous panel's count.
                if(menu!=Backdrop::title && (packed || s.gpuImage) &&
                   MenuMotion::panel(s.lastMenuHud,hud,missed-missedWorld)){
                    holdWorld=false;
                    liveMenu=true;
                    ++s.menuWorldPanels;
                    s.history.picture_frame=raw.game_frame-1;
                }
            }
#ifdef BAND3_NX2_FULL_HOST
            if(std::getenv("NX2_TEST_MENU_LAYERS"))
                std::printf("MenuLayers %llu mode %d base %u hud %u prior %u miss %d trim %d anim %llu baseMiss %d borrowed %llu\n",
                    (unsigned long long)s.swaps,int(menu),boundary,hud,s.lastMenuHud,int(missed),int(trimmed),
                    (unsigned long long)s.animatedMenus,int(missedWorld),
                    (unsigned long long)GetDiffuseCacheStats().trackTextureBorrows);
#endif
        }
    }
#endif
    if(s.streaming){
        const auto hud=raw.post_boundary<raw.draws.size()?raw.draws.size()-raw.post_boundary:0;
        const bool worldTick=kind==render::FrameKind::kWorld;
        if(worldTick && !(queued && s.pending.front().trimmed) && !s.renderer.occupied() &&
           VenueRender::canSplit(raw)){
            s.discardVenue=false;
#ifdef BAND3_NX2_VK
            // Vulkan packs [0, post_boundary) and the HUD packs the rest.
            // Keep that boundary intact instead of moving both sets of
            // draws. Explicit camera tables still need per-pass layout.
            const bool inPlace=s.gpu.active() && raw.cameras.empty();
            if(!inPlace){
                motion.dropPrefix(raw.post_boundary);
                s.venue.split(raw);
            }
            if(s.gpu.world(inPlace?raw:s.venue.scene)){
                if(!inPlace)s.venue.scene.draws.clear();
                ++s.stageRefreshes;
                if(promoted)++s.promotedWorlds;
                if(promoted==render::kProcPost)++s.extraWorlds;
            }else{
                // If packing failed, the worker needs an owned snapshot.
                if(inPlace)s.venue.split(raw);
#else
            {
                s.venue.split(raw);
#endif
                if(s.renderer.schedule(s.venue))++s.venueJobs;
            }
        }
        // TU5 normally submits a current track on both ticks. Only use a
        // world tick's panel when it includes a substantial overlay like
        // the last complete post. This avoids flashing a bare stage.
        if(kind==render::FrameKind::kPost && hud)s.lastHud=hud;
        // A dense previous post (for example a lyric change) is not a
        // reliable lower bound on the next track. Accept an actual track
        // draw even when the number of draws falls below half.
        const bool byCount=s.lastHud && hud>=std::max<size_t>(8,s.lastHud/2);
        const bool byTrack=hud>=8 && (queued?s.pending.front().track:s.track) && !missed;
        const bool fullHud=byCount || byTrack;
        if((worldTick || stageBetween) && byTrack && !byCount)++s.panelRecoveries;
        if(worldTick && fullHud)++s.trackWorld;
        if(worldTick || stageBetween){
            holdWorld=!fullHud;
            liveMenu=fullHud;
        }
        if(liveMenu)s.history.picture_frame=raw.game_frame-1;
    }
    if(still){
        s.world.reset();
        // A between-frame in the original renderer starts with the clean
        // post buffer and draws only the fresh overlay. Retain the real
        // boundary so no lens flares or outdated glyphs are composited.
        if(liveMenu)raw.proc_cmds=0;
    }else if(!render::ProcKnown(raw)){
        s.world.reset();
        if(s.history.picture_frame)s.history={};
    }else if(render::DrawsWorld(raw)){
        s.worldMenu=menu;
        s.worldHasMovie=hasMovie;
        s.world=std::make_shared<render::FrameCapture>(std::move(raw));
        ready=s.world;
    }else if(s.world && raw.game_frame-s.world->game_frame<=6){
        ready=render::ComposeFrame(*s.world,raw);
        if(!s.composites++)startupLog.note("Composed the first alternating 3D scene and overlay");
    }
    auto& capture=ready?*ready:raw;
#ifdef BAND3_NX2_FULL_HOST
    if(std::getenv("NX2_TEST_PAIR") && s.composites>=6 && s.composites<=9){
        std::printf("Layers %llu cmd %u boundary %u of %zu\n",static_cast<unsigned long long>(s.swaps),
                    capture.proc_cmds,capture.post_boundary,capture.draws.size());
        for(size_t j=0;j<capture.draws.size();++j){
            auto& d=capture.draws[j];
            if(d.rect[2]>10 && d.rect[3]>10)
                std::printf("Rect %zu shader %d position %.1f,%.1f size %.1fx%.1f texture %ux%u\n",
                        j,d.rect_shader,d.rect[0],d.rect[1],d.rect[2],d.rect[3],
                        d.tex?d.tex->width:0,d.tex?d.tex->height:0);
        }
    }
#endif
    // A post can arrive after its world was held instead of captured, as on
    // the tick a scene leaves the device renderer or a new screen opens. It
    // draws nothing of its own, so show the last complete picture again.
    // Anything that lasts longer than ten seconds is a real failure.
    bool repeatLast=false;
    if(!capture.draws.empty())s.emptyPosts=0;
    else if(!still && !s.transition && s.submitted && s.pixels.size()==640*360 && s.emptyPosts<600 &&
            (kind==render::FrameKind::kPost || missed)){
        if(!s.emptyPosts++ && !(s.emptyTotal&(s.emptyTotal+1)))
            startupLog.later("Repeated the last picture for an empty frame, "+std::to_string(missed)+" unsupported");
        ++s.emptyTotal;
#ifdef __SWITCH2__
        // The last picture exists on the display only, and stays there.
        if(s.fullOnDevice){
            if(queued)s.releasePacket();
            return band3_poll_display();
        }
#endif
        holdWorld=repeatLast=true;
    }
    if(capture.draws.empty() && !repeatLast && (!still || missed) && !(s.streaming && holdWorld)){
        // D3D creates the swap chain before Milo has submitted any draws.
        // The initial all-zero scanout has identical RGB in tiled or linear
        // order. Never reuse an old rasterized frame or hide a failed draw.
        // The end of a movie can submit an empty clear between panels.
        // Only accept a verified empty surface in that case.
        if((!s.transition && (s.submitted || s.frames)) || missed ||
           (!s.transition && s.clears>=8)){
            if(s.frames)startupLog.later("No captured draws for swap, clear count "+std::to_string(s.clears));
            return false;
        }
        // The movie can finish before streaming does. Keep accepting
        // explicitly cleared surfaces during this gap, checking every one.
        if(s.transition && s.clears==8 && !s.loggedGap){
            startupLog.later("Movie ended while loading. Waiting for the next draw");
            s.loggedGap=true;
        }
        if(swap.width!=1280 || swap.height!=720 || !swap.frontbuffer_ptr ||
           swap.frontbuffer_ptr>guestmem::kPhysicalBytes-1280*720*4)return false;
        constexpr size_t bytes=1280*720*4;
        auto* data=s.arena.TranslatePhysical(swap.frontbuffer_ptr,bytes);
        static constexpr std::array<uint8_t,4096> zeros{};
        static_assert(bytes%zeros.size()==0);
        if(!data)throw std::runtime_error("Unmapped display clear");
        for(size_t i=0;i<bytes;i+=zeros.size())
            if(std::memcmp(data+i,zeros.data(),zeros.size()))
                throw std::runtime_error("Scanout requires texture decoding");
        if(s.black.empty())s.black.assign(1280*720,0xff000000u);
        s.scanout={};
#ifdef BAND3_NX2_VK
        s.highway.reset();
#endif
        if(!band3_present_frame(s.black.data(),1280,720))return false;
        s.loadRefresh={};s.heldPost=0;
        if(!s.clears++ && (!s.transition || !s.loggedTransition)){
            startupLog.later(s.transition?"Cleared display between scenes":
                "Displayed initial black 1280x720 scanout before scene drawing");
            s.loggedTransition=bool(s.transition);
        }
        if(queued)s.releasePacket();
        return true;
    }
    render::RasterOptions opts{};
    // A native movie needs no software rasterizer. Use a smaller target
    // for 2D panels and 3D work, then scale once to the actual display.
    const uint32_t* frame=s.fullMovie(capture,movie);
    opts.width=frame?1280:640;opts.height=frame?720:360;
    opts.msaa=1;
    opts.lighting=false;
    opts.texture_passes=false;
    opts.self_shadow=false;
    opts.normal_maps=false;
    opts.post_buffer=true;
    opts.post_history=&s.history;
    if(frame)++s.fastFrames;
    const bool direct=frame!=nullptr;
    if(holdWorld){
        frame=s.pixels.data();
        ++s.heldWorlds;
    }else if(liveMenu){
        // A post with no UI removes the previous HUD.
        if(capture.post_boundary==capture.draws.size()
#ifdef BAND3_NX2_VK
            && !((s.streaming || s.gpuMenu) && s.gpu.active())
#endif
        ){
            s.pixels=s.history.picture;
            frame=s.pixels.data();
        }
    }
    const bool world=render::KindOf(capture)==render::FrameKind::kWorld;
    const bool complete=capture.composed && capture.post_boundary<capture.draws.size();
    const bool loadOverlay=liveMenu && capture.post_boundary<capture.draws.size();
    if(!IsLoadingMenu(loading) || (!complete && !world && !loadOverlay) ||
       hasMovie || s.worldHasMovie)s.loadRefresh={};
    if(direct){s.renderSamples=s.renderNs=s.rasterFrames=0;}
    else if(!s.renderSamples)s.sampleStart=State::Clock::now();
    // The title and calibration panels draw text only on the post tick.
    // A world tick can redraw a bare panel with its labels missing. Hold
    // the complete picture for exactly that tick, then take the next post.
    // Still present every swap so controls and worker timing stay live.
    const bool heldOverlay=!frame && world &&
       s.completedOverlay &&
       capture.game_frame==s.completedOverlay+1 && s.history.picture_frame==s.completedOverlay &&
       s.pixels.size()==size_t(opts.width)*opts.height;
    if(heldOverlay)frame=s.pixels.data();
    s.completedOverlay=0;
    // Do not rasterize a bare world between held overlays. Keep the real
    // history timestamps so post effects can reject a discontinuity.
    if(!frame && world && s.heldPost && capture.game_frame==s.heldPost+1)
        frame=s.pixels.data();
    s.heldPost=0;
    // An active transition has already taken focus. The native loading
    // indicator still advances each swap. Refresh the held overlay at once
    // when the title returns focus or the destination changes.
    if(menu!=Backdrop::stage && fastMenus && !frame && (complete || loadOverlay) && !s.worldHasMovie && !hasMovie &&
#ifdef BAND3_NX2_VK
       !s.gpuImage &&
#endif
       IsLoadingMenu(loading) &&
       s.loadRefresh.reuse(loading,State::Clock::now()) &&
       s.pixels.size()==size_t(opts.width)*opts.height){
        frame=s.pixels.data();
        if(complete)s.heldPost=capture.game_frame;
        ++s.loadRepeats;
    }else if(liveMenu)++s.liveOverlays;
    const bool fresh=!frame;
    bool composed=false;
    if(!frame){
        MixerCheckpoint();
        const auto before=State::Clock::now();
        auto raster=[&]{render::Rasterize(capture,opts,s.pixels);};
        bool accelerated=false;
#ifdef BAND3_NX2_VK
        s.gpuImage=s.deviceOnly=s.fullOnDevice=false;
        if(((s.streaming && menu==Backdrop::stage) || s.gpuMenu) &&
           liveMenu && capture.proc_cmds==0 &&
           s.gpu.active() && capture.post_boundary<=capture.draws.size() && s.backgroundValid()){
#ifdef __SWITCH2__
            s.deviceOnly=loading==MenuLoad::none &&
                         (!opts.gamma || capture.gamma.mode==render::GammaRamp::kNone);
#endif
            highwayFrame=s.highway.enabled && s.streaming && menu==Backdrop::stage && &capture==&raw &&
                missed==(queued?s.pending.front().missedWorld:s.missedWorld) &&
                !hasMovie && loading==MenuLoad::none && StageChords()
#ifdef __SWITCH2__
                && s.deviceOnly
#endif
                ;
            const auto* scrolling=highwayFrame &&
                s.highway.prepare(motion,capture,SongClockMs(s.arena).value_or(-1))?&motion:nullptr;
            accelerated=s.gpu.overlay(capture,s.history.picture,s.nativePixels,s.deviceOnly,s.gpuMenu,scrolling);
            s.gpuImage=accelerated;
            if(accelerated && !s.deviceOnly && opts.gamma)render::ApplyGamma(capture.gamma,s.nativePixels);
        }
#endif
#ifdef BAND3_NX2_VK
#ifdef BAND3_NX2_FULL_HOST
        if(!accelerated && menu==Backdrop::scene && std::getenv("NX2_TEST_SCENES"))
            std::printf("SceneFrame %llu still %d kind %d cmd %u movie %d/%d missed %u world %d boundary %u of %zu composed %d menuReady %d blocked %d\n",
                (unsigned long long)s.swaps,int(still),int(kind),capture.proc_cmds,int(hasMovie),int(s.worldHasMovie),missed,
                int(render::DrawsWorld(capture)),capture.post_boundary,capture.draws.size(),int(capture.composed),int(s.menuReady),int(s.sceneBlocked));
#endif
        // Draw a complete world and overlay pair in one pass. This replaces
        // the unlit 640x360 software picture at the start of a stage, while
        // the band gets ready, on the results and during menu loads. The
        // compositor still receives a half-size copy for its history and its
        // black test. A mesh neither renderer supports is absent from both.
        if(!accelerated && !still && s.composesOnGpu() && !hasMovie && !s.worldHasMovie &&
           (render::DrawsWorld(capture) || capture.composed) &&
           capture.post_boundary && capture.post_boundary<=capture.draws.size() && opts.width==640){
            if(s.blank.empty())s.blank.assign(640*360,0xff000000u);
#ifdef __SWITCH2__
            // The results and other screens without paired frames draw all of
            // a picture each time. Nothing here needs its pixels, so send it
            // straight to the display. Reading each one back halved the rate.
            const bool straight=kind==render::FrameKind::kFull && loading==MenuLoad::none &&
                (!opts.gamma || capture.gamma.mode==render::GammaRamp::kNone);
#else
            const bool straight=false;
#endif
            if(straight && s.gpu.world(capture) && s.gpu.overlay(capture,s.blank,s.nativePixels,true,true)){
                accelerated=s.fullOnDevice=true;
                ++s.fullPictures;
                if(s.pixels.size()!=640*360)s.pixels=s.blank;
            }else if(!straight && s.gpu.world(capture) && s.gpu.overlay(capture,s.blank,s.nativePixels,false,true)){
                if(opts.gamma)render::ApplyGamma(capture.gamma,s.nativePixels);
                s.pixels.resize(640*360);
                for(uint32_t y=0;y<360;++y)for(uint32_t x=0;x<640;++x)
                    s.pixels[y*640+x]=s.nativePixels[2*y*1280+2*x];
                s.history.picture=s.pixels;
                s.history.picture_w=640;s.history.picture_h=360;
                s.history.picture_frame=capture.game_frame;
                accelerated=composed=true;
                ++s.gpuComposites;
            }
        }
#endif
        bool parallel=fastMenus && mixerPoll;
#ifdef BAND3_NX2_FULL_HOST
        if(std::getenv("NX2_TEST_SERIAL_RENDER"))parallel=false;
#endif
        if(!accelerated && parallel){
            if(!s.testedRenderer){
                s.testedRenderer=true;
                startupLog.note(s.renderer.start()?std::string("Software renderer worker active")+s.renderer.placement():
                    std::string("Using inline software rendering"));
            }
            // Only split the immutable, single-sample post picture. With a
            // single alternate CPU, use it for the track whenever the band
            // is idle. Never wait behind, cancel or queue a venue update.
            bool split=false;
            if(s.streaming && liveMenu && menu==Backdrop::stage &&
               capture.post_boundary<capture.draws.size() &&
               capture.draws.size()-capture.post_boundary>=8 &&
               opts.height==360 && capture.proc_cmds==0 && s.backgroundValid()){
                if(!s.testedForeground){
                    s.testedForeground=true;
                    startupLog.note(s.foreground.start(&s.renderer)?
                        "Track renderer has a dedicated worker":"Track renderer sharing available CPUs");
                }
                auto& worker=s.foreground.canSplit()?s.foreground:s.renderer;
                if(worker.canSplit()){
                    // The highway widens toward the bottom. Measured work
                    // on song frames balances near row 279 of 360.
                    constexpr uint32_t cut=279;
                    bool top=false,bottom=false;
                    worker.draw([&]{top=render::RasterizeHeldRows(capture,opts,s.pixels,0,cut);},
                                [&]{bottom=render::RasterizeHeldRows(capture,opts,s.pixels,cut,opts.height);});
                    split=top && bottom;
                    if(split){
                        if(opts.gamma)render::ApplyGamma(capture.gamma,s.pixels);
                        ++s.splitFrames;
                    }
                }
            }
            if(!split)s.renderer.draw(raster);
        }else if(!accelerated)raster();
        s.renderNs+=std::chrono::duration_cast<std::chrono::nanoseconds>(State::Clock::now()-before).count();
        MixerCheckpoint();
        ++s.rasterFrames;
        if(s.pixels.size()!=size_t(opts.width)*opts.height)return false;
        if(capture.composed && capture.post_boundary<capture.draws.size())
            s.completedOverlay=capture.game_frame;
        if(menu!=Backdrop::off && menu==s.worldMenu && (menu!=Backdrop::scene || composed) && !still && !hasMovie && !s.worldHasMovie &&
           alternating && capture.composed &&
           capture.post_boundary>0 && s.history.picture_frame==capture.game_frame &&
           s.history.picture.size()==640*360){
            // Keep the actual pre-HUD colors. Ignore fades to black.
            unsigned lit=0;
            for(size_t i=0;i<s.history.picture.size();i+=257)
                if(s.history.picture[i]&0x00c0c0c0u)++lit;
            if((lit>=22 || (menu==Backdrop::scene && lit)) && (menu!=Backdrop::stage || complete)){
                s.frozen=menu;
                if(menu==Backdrop::stage){
                    s.stageCadence.captured(State::Clock::now());
                    ++s.stageRefreshes;
                    s.streaming=s.renderer.available() && !s.venueFailed;
#ifdef BAND3_NX2_VK
                    s.streaming=s.streaming || s.gpu.active();
#endif
#ifdef BAND3_NX2_FULL_HOST
                    if(std::getenv("NX2_TEST_PAIRED_STAGE"))s.streaming=false;
#endif
                    s.lastHud=capture.draws.size()-capture.post_boundary;
                    if(s.streaming && !s.venueJobs){
#ifdef BAND3_NX2_VK
                        if(s.gpu.active())
                            startupLog.note("Vulkan live stage enabled, 1280x720 venue and track");
                        else
#endif
                            startupLog.note("Live stage worker enabled, 640x360 venue and track");
                    }
                }
                ++s.stills;
                if(!(s.stills&(s.stills-1)))
                    startupLog.later("Menu backdrop captured at swap "+std::to_string(s.swaps));
            }
        }
        frame=s.pixels.data();
    }
    if(still)s.history.picture_frame=capture.game_frame;
    if(liveMenu && menu==Backdrop::stage){
        ++s.stageOverlays;
        if(!s.streaming && (!loadOverlay || s.stageCadence.refresh(State::Clock::now()))){
            s.frozen=Backdrop::off;
            s.completedOverlay=capture.game_frame;
        }
    }
    // Fade length depends on time and can exceed four frames. Keep the
    // verified-clear window through the fade until a new scene starts.
    const bool movieDraw=movie && std::any_of(capture.draws.begin(),capture.draws.end(),
        [&](const auto& d){return d.tex==movie;});
    if(movieDraw)s.transition=true;
    else if(s.clears || render::ProcKnown(capture))s.transition=false;
    s.clears=0;
    if(!ScanoutBlit::valid(opts.width,opts.height,rect))return false;
    // During this world tick, pixels still holds the exact previous overlay.
    // The guest swap, vblank, exit chord and pad sampling must all run.
    // Submit every changed frame and every native status hint normally.
    const bool eligible=fastMenus && !direct && loading==MenuLoad::none && !hasMovie &&
        !movieDraw && frame==s.pixels.data() && s.pixels.size()==640*360 &&
        menu!=Backdrop::off && (menu==s.frozen || menu==Backdrop::stage);
    const bool repeat=s.scanout.advance(rect,eligible,(holdWorld || heldOverlay) && !missed);
#ifdef BAND3_NX2_VK
    // Keep the software history at its original extent. A held stage
    // frame must reuse the last complete native overlay, never a stale
    // copy of the initial CPU background.
    if(s.gpuImage && s.gpu.active() && (s.streaming || s.gpuMenu) && (fresh || holdWorld) &&
       (!s.deviceOnly || loading==MenuLoad::none)){
        opts.width=1280;opts.height=720;
        frame=s.deviceOnly?nullptr:s.nativePixels.data();
    }
#endif
#ifdef BAND3_NX2_VK
    // A world tick can hold the previous complete picture. Keep it at full
    // size while the last render was a GPU composite.
    if(fresh)s.composedPixels=composed;
    if(s.fullOnDevice && fresh){
        opts.width=1280;opts.height=720;
        frame=nullptr;
    }else if(s.composedPixels && frame==s.pixels.data() && s.nativePixels.size()==1280*720){
        opts.width=1280;opts.height=720;
        frame=s.nativePixels.data();
    }
#endif
    if(repeat)++s.repeats;
    // A live framebuffer wait plus scanout can consume several audio blocks.
    // Never switch workers while a mapped device framebuffer is in use.
    if(fastMenus)MixerCheckpoint();
#ifdef __SWITCH2__
    if(repeat){
        if(!band3_poll_display())return false;
    }else if(!band3_present_scaled(frame,opts.width,opts.height,rect,fastMenus?loading:MenuLoad::none))return false;
#else
    if(opts.width!=1280 || rect.width!=1280 || rect.height!=720){
#ifdef BAND3_NX2_FULL_HOST
        // The test runner still receives every swap. Verify every proposed
        // reuse against a complete, independently scaled image.
        if(repeat){
            std::vector<uint32_t> check(1280u*720u);
            if(!s.blit.write(frame,opts.width,opts.height,rect,check.data(),1280) || check!=s.display)
                throw std::runtime_error("Held world image changed during scanout");
        }
#endif
        s.display.resize(1280u*720u);
        if(!s.blit.write(frame,opts.width,opts.height,rect,s.display.data(),1280))return false;
        frame=s.display.data();
    }
    if(!band3_present_frame(frame,1280,720))return false;
#endif
#ifdef BAND3_NX2_VK
    s.highway.presented(s.gpu,s.swaps,highwayFrame && fresh && s.gpuImage && !repeat);
    s.highway.schedule(s.gpu);
#endif
    if(fastMenus)MixerCheckpoint();
    if(!s.frames++)startupLog.note("Presented first captured game frame");
    if(menu!=Backdrop::stage || direct){
        s.stageRate.suspend();
        s.lastFresh={};
        s.freshCount=0;
        s.longestWorld=s.longestOther=0;
    }else if(fresh){
        const auto now=State::Clock::now();
        if(s.lastFresh!=State::Clock::time_point{} && s.freshCount<s.freshUs.size()){
            const auto us=std::chrono::duration_cast<std::chrono::microseconds>(now-s.lastFresh).count();
            s.freshUs[s.freshCount++]=uint32_t(std::min<int64_t>(us,UINT32_MAX));
            auto& longest=kind==render::FrameKind::kWorld?s.longestWorld:s.longestOther;
            longest=std::max(longest,s.freshUs[s.freshCount-1]);
            if(s.streaming && liveMenu && alternating && loading==MenuLoad::none){
                unsigned views=0;
                uint32_t worst=0;
#ifdef BAND3_NX2_VK
                views=s.highway.intervalViews();
                worst=s.highway.longestInterval();
#endif
                s.stageRate.sample(s.freshUs[s.freshCount-1],kind==render::FrameKind::kWorld,
                                   promoted!=0,views,worst,uint32_t(audioProgress.load(std::memory_order_relaxed)));
            }
        }
        s.lastFresh=now;
    }
    if(!direct && ++s.renderSamples==60){
        auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(State::Clock::now()-s.sampleStart).count();
        const auto rate=ns>0?590000000000ull/ns:0;
        const auto cache=GetDiffuseCacheStats();
        std::string clock;
#ifdef BAND3_NX2_VK
        if(s.gpuMenu){
            clock=", menu backgrounds "+std::to_string(s.animatedMenus)+
                  ", menu world panels "+std::to_string(s.menuWorldPanels)+
                  ", menu world ticks "+std::to_string(s.menuWorldCount)+
                  ", menu HUD draws "+std::to_string(s.menuHudCount)+
                  ", partial scenes "+std::to_string(s.partialMenus);
        }
#endif
        if(menu==Backdrop::stage && progress.started){
            const auto mesh=GetPackedMeshCacheStats();
            clock=", live venues "+std::to_string(s.venueDone)+"/"+std::to_string(s.venueJobs)+
                ", mean venue "+std::to_string(s.venueUs/std::max<uint64_t>(s.venueDone,1))+
                " us, extra track frames "+std::to_string(s.trackWorld)+
                ", promoted worlds "+std::to_string(s.promotedWorlds)+
                ", extra worlds "+std::to_string(s.extraWorlds)+
                ", venue backoffs "+std::to_string(s.stageRate.fallbacks)+
                ", partial venue trials "+std::to_string(s.stageRate.partialTrials)+
                ", venue interruptions "+std::to_string(s.stageRate.interruptions)+
                ", mesh hits "+std::to_string(mesh.hits)+", mesh misses "+std::to_string(mesh.misses)+
                ", unseen passes skipped "+std::to_string(s.unseen[0])+"/"+std::to_string(s.unseen[1])+"/"+std::to_string(s.unseen[2])+"/"+std::to_string(s.unseen[3])+
                ", movie reuses "+std::to_string(cache.movieReuses)+", glow draws "+std::to_string(s.glows)+
                ", native palettes "+std::to_string(s.palettes)+", constant batches saved "+
                std::to_string(s.constants)+", face packets saved "+std::to_string(s.facePackets);
            clock+=", device binds saved "+std::to_string(s.shaderSaves)+
                ", device states saved "+std::to_string(s.stateSaves)+
                ", instance uploads saved "+std::to_string(s.instanceSaves);
            if(s.freshCount){
                clock+=", world gap max "+std::to_string(s.longestWorld)+
                    " us, other gap max "+std::to_string(s.longestOther)+" us";
                std::sort(s.freshUs.begin(),s.freshUs.begin()+s.freshCount);
                clock+=", fresh gap p95 "+std::to_string(s.freshUs[(95*s.freshCount-1)/100])+
                    " us, worst "+std::to_string(s.freshUs[s.freshCount-1])+" us";
            }
            clock+=", track hits "+std::to_string(s.trackHits)+", track misses "+std::to_string(s.trackMisses)+
                ", parallel track "+std::to_string(s.splitFrames)+
                ", recovered panels "+std::to_string(s.panelRecoveries)+
                ", particle draws "+std::to_string(s.particleDraws)+", quads "+std::to_string(s.particles)+
                ", rejected "+std::to_string(s.particleMisses)+
                ", shared budget textures "+std::to_string(cache.trackTextureBorrows)+
                ", meshes "+std::to_string(cache.trackMeshBorrows)+
                ", over budget "+std::to_string(cache.trackBudgetMisses);
            clock+=", world texture borrows "+std::to_string(cache.worldTextureBorrows)+
                ", world mesh borrows "+std::to_string(cache.worldMeshBorrows)+
                ", world over budget "+std::to_string(cache.worldBudgetMisses);
            if(auto ms=SongClockMs(s.arena)){
                const auto stamp=audioProgress.load(std::memory_order_relaxed);
                clock+=", song clock "+std::to_string(*ms)+" ms at "+
                    Progress::elapsed(progress.start,State::Clock::now())+" ms, audio "+
                    std::to_string(stamp>>32)+" blocks, "+std::to_string(uint32_t(stamp))+" drains";
            }
#ifdef BAND3_NX2_VK
            clock+=s.highway.stats();
#endif
        }
        if(s.lighting.enabled && (menu==Backdrop::stage || MenuWorldAnimated(menu))){
            const auto& l=s.lighting;
            clock+=", lit passes "+std::to_string(l.lights)+", points "+std::to_string(l.points)+
                ", boxes "+std::to_string(l.boxes)+", AO "+std::to_string(l.occlusion)+
                ", shadow requests "+std::to_string(l.casters)+", UV transforms "+std::to_string(l.uvs)+
                ", shader matches "+std::to_string(l.matched)+"/"+std::to_string(l.sampled)+
                ", lighting fallbacks "+std::to_string(l.rejected)+", addressed textures "+std::to_string(l.addressed)+
                ", overlay transforms "+std::to_string(l.overlays)+", pending "+std::to_string(l.pendingUvs)+
                ", GPU composites "+std::to_string(s.gpuComposites)+", full pictures "+std::to_string(s.fullPictures)+
                ", texture checks MiB "+std::to_string(cache.comparedBytes>>20)+" and "+std::to_string(cache.sampled)+
                " sampled, fur layers merged "+std::to_string(s.furLayers)+", empty posts "+std::to_string(s.emptyTotal);
#ifdef BAND3_NX2_FULL_HOST
            if(s.compareRegular)
                clock+=", regular probes "+std::to_string(s.regularSeen)+", valid "+std::to_string(s.regularValid)+
                    ", matched "+std::to_string(s.regularMatch)+", stable "+std::to_string(s.regularStable)+
                    ", stable matches "+std::to_string(s.regularStableMatch);
#endif
        }
        if(const auto waits=TakeWaitReport();!waits.empty())startupLog.later(waits);
        startupLog.later("Scene "+std::to_string(opts.width)+"x"+std::to_string(opts.height)+
            ", last 60 swaps "+std::to_string(rate/10)+"."+std::to_string(rate%10)+
            " FPS, "+std::to_string(s.rasterFrames)+" rasterized, mean raster "+
            std::to_string(s.renderNs/(1000*std::max<uint64_t>(1,s.rasterFrames)))+
            " us, texture hits "+std::to_string(cache.hits)+", misses "+std::to_string(cache.misses)+
            ", outfits "+std::to_string(cache.resolvedTargets)+", outfit hits "+std::to_string(cache.targetHits)+
            ", material fallbacks "+std::to_string(cache.materialFallbacks)+
            ", instances "+std::to_string(s.instances)+", missed batches "+std::to_string(s.batchMisses)+
            ", venue frames "+std::to_string(s.stageRefreshes)+", live stage overlays "+std::to_string(s.stageOverlays)+
            ", live menu overlays "+std::to_string(s.liveOverlays)+", omitted meshes "+std::to_string(s.omitted)+
            ", held scanouts "+std::to_string(s.repeats)+clock);
        s.renderSamples=s.renderNs=s.rasterFrames=s.freshCount=0;
        s.longestWorld=s.longestOther=0;
    }
    if(s.frames%300==0){
        auto line="Presented "+std::to_string(s.frames)+" frames, "+std::to_string(s.movieFrames)+" movie frames decoded";
        if(s.windowMovies)line+=", mean plane conversion "+std::to_string(s.decodeNs/(s.windowMovies*1000))+
            " us, direct movie frames "+std::to_string(s.fastFrames);
        startupLog.later(line);
        s.windowMovies=s.decodeNs=s.fastFrames=0;
    }
    if(queued)s.releasePacket();
    else {s.frame=render::FrameCapture{};s.motion={};TrackCaptureFrame(s.frame);s.missed=s.missedWorld=0;s.track=false;}
    return true;
}
// Same policy as src/Hooks/graphics.cpp in native-only mode. The sync GPU
// never resolves outfit targets into Xbox memory. Requesting compression
// would enqueue a readback of a texture that has no emulated backing.
// Leave the ordinary merge, draw, and character readiness checks intact.
REX_EXTERN(OutfitConfig__CompressTextures){
    (void)ctx;
    auto& s=scene(base);
    if(!s.outfitRequests++)startupLog.note("Using uncompressed character outfits");
}
REX_EXTERN(RndCam__Select){
    const auto camera=ctx.r3.u32;
    __imp__RndCam__Select(ctx,base);
    scene(base).camera=camera;
}
REX_EXTERN(DxCam__Select){
    const auto camera=ctx.r3.u32;
    const auto caller=ctx.lr;
    __imp__DxCam__Select(ctx,base);
    auto& s=scene(base);
    if(s.selecting)s.selecting->select(s.motion,uint32_t(caller),camera,s.frame.draws.size());
    s.camera=camera;
}
// DxMultiMesh submits one geometry for every transform in a guest list.
// It bypasses DxMesh::DrawFaces. As on desktop, finish each material pass
// before the next shader selection overwrites its device state.
REX_EXTERN(DxMultiMesh__DrawShowing){
    auto& s=scene(base);
    if(!s.target_depth && !s.processing && s.omitWorldMesh()){
        ++s.omitted;
        return;
    }
    struct Restore{
        State& s;
        State::Batch outer;
        uint32_t material,mesh;
        ~Restore(){s.batch=outer;s.material=material;s.mesh=mesh;}
    } restore{s,s.batch,s.material,s.mesh};
    s.mesh=0;
    s.batch={ctx.r3.u32,0,0};
    __imp__DxMultiMesh__DrawShowing(ctx,base);
    // The TU5 path selects a shader before every batched draw. An
    // empty list, a rejected mesh or a disabled draw mode returns
    // before that selection. Honor those no-ops even with a valid mesh.
    if(s.batch.passes)s.captureBatch();
}
REX_EXTERN(RndShader__SelectConfig){
    const auto mat=ctx.r3.u32;
    auto& s=scene(base);
    if(s.batch.object && !s.mesh){
        if(s.batch.passes)s.captureBatch();
        ++s.batch.passes;
        s.batch.material=mat;
    }
    // Only allow device-only shortcuts inside the two recognized TU5
    // selection sites. Nested or indirect selections restore the outer scope.
    struct Selection {
        State& state;
        uint32_t old;
        ~Selection(){state.nativeSelection=old;}
    } scope{s,s.nativeSelection};
    s.nativeSelection=(ctx.lr==0x82738ed4 && ctx.r4.u32==18) ? 18 :
                      (ctx.lr==0x8273f56c && ctx.r4.u32==12) ? 12 : 0;
    __imp__RndShader__SelectConfig(ctx,base);
    s.material=mat;
}
// Count notifications made by the game. An input transition, swing or
// particle is not by itself evidence that a note registered.
REX_EXTERN(GemTrack__Hit){
    __imp__GemTrack__Hit(ctx,base);
    ++scene(base).trackHits;
}
REX_EXTERN(GemTrack__Miss){
    __imp__GemTrack__Miss(ctx,base);
    ++scene(base).trackMisses;
}
REX_EXTERN(TrackDir__DrawShowing){
    auto& s=scene(base);
    const auto before=s.frame.draws.size();
    const auto sealed=s.sealed;
    gpu::TrackSelection selection;
    struct RestoreSelection {
        State& state;
        gpu::TrackSelection* prior;
        ~RestoreSelection(){state.selecting=prior;}
    } restore{s,s.selecting};
    s.selecting=nullptr;
    if(!restore.prior && s.liveStage() && s.frame.post_boundary<=before &&
       StageChords() && ctx.r3.u32 && ctx.r3.u32<=UINT32_MAX-440){
        if(auto* p=s.arena.Translate(ctx.r3.u32+436,4)){
            selection.speed=std::bit_cast<float>(MenuWord(p));
            s.motion.songMs=SongClockMs(s.arena).value_or(-1);
            s.selecting=&selection;
        }
    }
    __imp__TrackDir__DrawShowing(ctx,base);
    if(s.selecting && s.sealed==sealed)selection.select(s.motion,0,0,s.frame.draws.size());
    if(!s.target_depth && !s.processing && s.sealed==sealed &&
       s.frame.post_boundary<=before && s.frame.draws.size()>before)s.track=true;
}
// The title integrates size, colour and motion once per picture. Its fades are
// tuned for 60 Hz, so split a late frame's step for the small effects on the
// highway. They then follow the same curve at any frame rate.
REX_EXTERN(RndParticleSys__MoveParticles){
    constexpr double tick=0.5; // half of a 30 Hz frame unit
    const double now=ctx.f1.f64,step=ctx.f2.f64;
    const auto* count=view && view->arena.Base()==base?view->arena.Translate(ctx.r3.u32+0x104,4):nullptr;
    uint32_t active=0;
    if(count){std::memcpy(&active,count,4);active=std::byteswap(active);}
    if(!active || active>96 || !(step>tick*1.25 && step<=tick*8)){
        __imp__RndParticleSys__MoveParticles(ctx,base);
        return;
    }
    const int parts=int(std::ceil(step/tick-0.25));
    const auto system=ctx.r3;
    for(int i=1;i<=parts;++i){
        ctx.r3=system;
        ctx.f1.f64=float(i==parts?now:now-step*(parts-i)/parts);
        ctx.f2.f64=float(step/parts);
        __imp__RndParticleSys__MoveParticles(ctx,base);
    }
}
REX_EXTERN(DxParticleSys__DrawParticles){
    const auto sys=ctx.r3.u32;
    __imp__DxParticleSys__DrawParticles(ctx,base);
    auto& s=scene(base);
    if(s.target_depth || s.processing || s.omitWorldMesh())return;
    const auto before=s.frame.draws.size();
    const auto quads=s.frame.particles;
    if(!CaptureParticles(s.arena,s.frame,sys,s.camera)){++s.particleMisses;return;}
    const auto count=s.frame.draws.size()-before;
    s.submitted+=count;
    s.particleDraws+=count;
    s.particles+=s.frame.particles-quads;
}
REX_EXTERN(DxMesh__DrawShowing){
    MixerCheckpoint();
    auto& s=scene(base);
    // The discarded world pass otherwise still builds Xbox shader state
    // and submits every hidden mesh. Do not skip offscreen passes, the
    // actual menu overlay or a world that is still being captured.
    if(!s.target_depth && !s.processing && s.omitWorldMesh()){
        ++s.omitted;
        return;
    }
    struct Restore {
        State& s;
        uint32_t mesh,material;
        bool native;
        ~Restore(){s.mesh=mesh;s.material=material;s.nativeMesh=native;}
    } restore{s,s.mesh,s.material,s.nativeMesh};
    s.nativeMesh=false;
    s.mesh=ctx.r3.u32;
    s.material=0;
    if(s.mesh && s.mesh<=UINT32_MAX-0xfc){
        if(auto* p=s.arena.Translate(s.mesh+0xf8,4))
            s.material=render::sync_gpu::LoadBE32(p);
    }
    __imp__DxMesh__DrawShowing(ctx,base);
}
// The native scene lights and shades from the captured material. It has no use
// for the title's shadow maps or its motion blur vectors, which draw whole
// characters again into textures nobody reads. Every picture that can still
// reach the software path keeps them.
REX_EXTERN(NgLight__RenderShadows){
    if(view && view->arena.Base()==base && view->skipsUnseen()){++view->unseen[0];return;}
    __imp__NgLight__RenderShadows(ctx,base);
}
REX_EXTERN(RndShadowMap__PrepShadow){
    if(view && view->arena.Base()==base && view->skipsUnseen()){
        ++view->unseen[1];
        ctx.r3.u64=0; // no shadow prepared, the title's own answer without a light
        return;
    }
    __imp__RndShadowMap__PrepShadow(ctx,base);
}
REX_EXTERN(RndVelocityBuffer__Draw){
    if(view && view->arena.Base()==base && view->gpu.active() && !view->unseenOff){
        ++view->unseen[2];
        ctx.r3.u64=0; // no velocity texture this frame
        return;
    }
    __imp__RndVelocityBuffer__Draw(ctx,base);
}
// More pictures which only the title's own post shader would read: wrinkle
// maps, spotlight beams, soft particles, bloom and depth of field. Each skip
// leaves the state of a frame without that effect.
REX_EXTERN(RndTexBlender__DrawShowing){
    // Normal maps only. Outfits are put together before the stage starts.
    if(view && view->arena.Base()==base && view->streaming && view->skipsPost()){++view->unseen[3];return;}
    __imp__RndTexBlender__DrawShowing(ctx,base);
}
REX_EXTERN(NgSpotlightDrawer__RenderScene){
    // The branch the title takes when no light has a beam.
    auto* drawn=view && view->arena.Base()==base && view->skipsPost()?view->arena.Translate(0x82cc77d8u,1):nullptr;
    const auto* self=drawn?view->arena.Translate(ctx.r3.u32,4):nullptr;
    const auto* table=self?view->arena.Translate(render::sync_gpu::LoadBE32(self)+88,4):nullptr;
    if(!table){__imp__NgSpotlightDrawer__RenderScene(ctx,base);return;}
    ++view->unseen[3];
    *drawn=0;
    rex::runtime::ResolveIndirectFunction(render::sync_gpu::LoadBE32(table))(ctx,base);
}
REX_EXTERN(RndSoftParticleBuffer__DoPost){
    if(view && view->arena.Base()==base && view->skipsPost()){
        // Forget the queued systems, as at the end of the original.
        ++view->unseen[3];
        const auto* shaders=view->arena.Translate(0x82c76ce0u,4);
        if(auto* flags=shaders?view->arena.Translate(render::sync_gpu::LoadBE32(shaders),64):nullptr)flags[63]=0;
        ctx.r3.u64=ctx.r3.u32+16;
        ObjPtrList_CharWeightSetter_ObjectDir__clear(ctx,base);
        return;
    }
    __imp__RndSoftParticleBuffer__DoPost(ctx,base);
}
REX_EXTERN(NgPostProc__DoBloom){
    if(view && view->arena.Base()==base && view->skipsPost()){++view->unseen[3];return;}
    __imp__NgPostProc__DoBloom(ctx,base);
}
REX_EXTERN(NgDOFProc__DoPost){
    if(view && view->arena.Base()==base && view->skipsPost()){++view->unseen[3];return;}
    __imp__NgDOFProc__DoPost(ctx,base);
}
REX_EXTERN(DxMesh__SetTransforms){
    if(view && view->arena.Base()==base && ctx.lr==0x82738e8c && view->mesh==ctx.r3.u32 &&
       !view->batch.object && view->nativeDraw() &&
       ReadyStageTransforms(view->arena,view->mesh,view->gpu.active(),[&](uint32_t transform){
           const auto keep=ctx;
           ctx.r3.u64=transform;
           RndTransformable__WorldXfm_Force(ctx,base);
           ctx=keep;
       })){
        view->nativeMesh=true;
        ++view->palettes;
        return;
    }
    __imp__DxMesh__SetTransforms(ctx,base);
}
// All calls originate in individually fingerprinted TU5 bodies. The captured
// material supplies blend/depth flags, and CaptureMultiMesh reads the original
// instance list. The guest's list, cull mode and material selection stay live.
extern "C" void band3_stage_shader(const unsigned char* base,unsigned type,
                                    unsigned long long options,unsigned material) noexcept {
    if(!view || view->arena.Base()!=base)return;
    auto& active=view->lighting;
    active.type=type;active.options=options;active.material=material;
}
extern "C" bool band3_stage_native(const unsigned char* base,unsigned kind,unsigned object) noexcept {
    if(!view || !object || view->arena.Base()!=base || !view->nativeDraw())return false;
    auto& s=*view;
    const bool regular=s.nativeSelection==18 && s.mesh && !s.batch.object &&
                       s.nativeMesh && s.material==object;
    const bool batch=s.batch.object && !s.mesh && s.batch.passes && s.batch.material;
    switch(kind){
    case 1: if(!regular)return false; ++s.shaderSaves;return true;
    case 2: if(!batch || s.nativeSelection!=12 || s.batch.material!=object)return false;
            ++s.shaderSaves;return true;
    case 3: if(s.lightingWorld())return false;
            [[fallthrough]];
    case 4: if(!regular)return false; ++s.stateSaves;return true;
    case 5: if(!batch || s.batch.object!=object || s.material!=s.batch.material)return false;
            ++s.instanceSaves;return true;
    default:return false;
    }
}
REX_EXTERN(NgMat__SetRegularShaderConst){
#ifdef BAND3_NX2_FULL_HOST
    // Read-only comparison. Run the original setter even on a full match.
    if(view && view->compareRegular && view->arena.Base()==base && ctx.lr==0x824aa0ec &&
       view->nativeMesh && view->nativeSelection==18 && view->material==ctx.r3.u32 &&
       view->nativeDraw() && view->lightingWorld()){
        ++view->regularSeen;
        StageConstants probe;
        const bool valid=probe.capture(view->arena,ctx.r3.u32,ctx.r4.u32);
        const bool stable=valid && probe.canSkip(view->arena);
        __imp__NgMat__SetRegularShaderConst(ctx,base);
        if(valid){
            const bool match=probe.compare(view->arena);
            ++view->regularValid;
            view->regularMatch+=match;
            view->regularStable+=stable;
            view->regularStableMatch+=stable && match;
        }
        return;
    }
#endif
    // Animated world materials use the game's freshly selected registers.
    // The unlit HUD reads its colour directly from the selected material.
    if(view && view->arena.Base()==base && ctx.lr==0x824aa0ec && view->nativeMesh &&
       view->material==ctx.r3.u32 && view->nativeDraw() && !view->lightingWorld()){
        ++view->constants;
        return;
    }
    __imp__NgMat__SetRegularShaderConst(ctx,base);
}
REX_EXTERN(DxMesh__DrawFaces){
    auto& s=scene(base);
    // Only the single-pass call from DrawShowing. Preserve all other
    // callers and fall through to TU5 if the capture is unsupported.
    if(ctx.lr==0x82738ee8 && s.nativeMesh && s.nativeDraw()){
        const auto* m=s.arena.Translate(s.mesh,0x114);
        if(m && render::sync_gpu::LoadBE32(m+0x110)==ctx.r3.u32){
            if(CaptureMesh(s.arena,s.frame,s.mesh,s.material,s.camera)){
                const auto at=s.frame.draws.size()-1;
                s.shade(at,s.material);s.glow(at,s.material);
                ++s.submitted;++s.facePackets;return;
            }
            __imp__DxMesh__DrawFaces(ctx,base);
            s.miss();return;
        }
    }
    __imp__DxMesh__DrawFaces(ctx,base);
    if(!s.mesh)return;
    if(s.target_depth){
        if(auto* target=PendingDiffuseTarget())
            CaptureMesh(s.arena,*target,s.mesh,s.material,s.camera);
        return;
    }
    if(s.omitWorldMesh()){++s.omitted;return;}
    // DrawFur submits one mesh once per layer, each a little further out and
    // thinner. Keep the first as an ordinary surface. Without it hats, boots
    // and hair with this material leave a hole in the character.
    const auto* material=s.arena.Translate(s.material,0x110);
    const bool fur=s.material && material && render::sync_gpu::LoadBE32(material+0x10c);
    if(fur && s.furMesh==s.mesh && s.furDraw==s.frame.draws.size()){++s.furLayers;return;}
    if(CaptureMesh(s.arena,s.frame,s.mesh,s.material,s.camera,fur)){
        if(fur){s.furMesh=s.mesh;s.furDraw=s.frame.draws.size();}
        const auto at=s.frame.draws.size()-1;
        s.shade(at,s.material);s.glow(at,s.material);
        ++s.submitted;
    }
    else s.miss();
}
REX_EXTERN(OutfitConfig__MatSwap__Compose){
    // Many screen effects also use no-depth targets. Capture only the
    // diffuse target belonging to the current MatSwap, while it is built.
    auto& s=scene(base);
    struct Restore {
        State& s;
        uint32_t old;
        ~Restore(){s.outfitTarget=old;}
    } restore{s,s.outfitTarget};
    auto field=[&](uint32_t at,uint32_t offset)->uint32_t{
        if(!at || at>UINT32_MAX-offset-3)return 0;
        auto* ptr=s.arena.Translate(at+offset,4);
        return ptr?render::sync_gpu::LoadBE32(ptr):0;
    };
    s.outfitTarget=field(field(ctx.r3.u32,8),0x94);
    __imp__OutfitConfig__MatSwap__Compose(ctx,base);
}
REX_EXTERN(DxTex__MakeDrawTarget){
    const auto target=ctx.r3.u32;
    __imp__DxTex__MakeDrawTarget(ctx,base);
    auto& s=scene(base);
    if(s.target_depth==s.targets.size())throw std::runtime_error("Too many nested render targets");
    s.targets[s.target_depth++]=target;
    if(target && s.outfitTarget==target)BeginDiffuseTarget(s.arena,target);
    if(target==s.movieTarget){s.movieTarget=0;s.movie={};}
}
REX_EXTERN(DxTex__FinishDrawTarget){
    auto& s=scene(base);
    if(s.target_depth && s.outfitTarget && s.outfitTarget==ctx.r3.u32){
        MixerCheckpoint();
        EndDiffuseTarget(s.arena,ctx.r3.u32);
    }
    __imp__DxTex__FinishDrawTarget(ctx,base);
    if(s.target_depth)--s.target_depth;
}
REX_EXTERN(DxRnd__DrawRect_82733538){
    const auto rnd=ctx.r3.u32,rect=ctx.r4.u32,mat=ctx.r5.u32;
    const auto shader=ctx.r6.s32;
    const auto color=ctx.r7.u32,end=ctx.r8.u32,lower=ctx.r9.u32;
    __imp__DxRnd__DrawRect_82733538(ctx,base);
    auto& s=scene(base);
    const bool movie=shader==render::kMovieShader;
    if(s.target_depth && !movie){
        if(auto* target=PendingDiffuseTarget())
            CaptureRect(s.arena,*target,rnd,rect,mat,shader,color,end,lower);
        return;
    }
    if(!movie && s.processing && (s.frame.proc_cmds&3u)!=3u)return;
    // Blur, downsampling and depth of field write the title's own half-size
    // buffers, with nothing bound here to say so. On the results screen the
    // first one covered a quarter of the picture in black.
    if(s.processing && (shader==1 || shader==3 || shader==4))return;
    if(movie){
        s.movieTarget=0;
        if(!mat || !s.decode(mat)){s.miss();return;}
        if(s.target_depth){s.movieTarget=s.targets[s.target_depth-1];return;}
    }
    if(s.target_depth)return;
    auto* material=mat?s.arena.Translate(mat,0x98):nullptr;
    const auto source=material?render::sync_gpu::LoadBE32(material+0x94):0;
    const bool resolved=movie || (source && source==s.movieTarget);
    if(CaptureRect(s.arena,s.frame,rnd,rect,mat,movie?6:shader,color,end,lower,resolved?&s.movie:nullptr)){
        ++s.submitted;
        if(resolved && !s.movieCopies++)startupLog.note("Movie texture reached the back buffer");
    }else s.miss();
}
// TU5's final D3D draw packet emitters. See src/Render/gpu_skip.cpp.
// Keep the game's original draw and shader setup, including the device
// shadow read by CaptureMesh. The sync-only GPU never draws their pixels.
// Leave all query draws, other callers, offscreen and post operations,
// clears, resolves, BeginIndexedVertices, fences and swaps alone.
REX_EXTERN(__imp__rex_sub_828644C0);
REX_EXTERN(__imp__rex_sub_828640D0);
REX_EXTERN(__imp__rex_sub_82863B70);
namespace {
bool nativeBackBuffer(const uint8_t* base){
    return fastMenus && view && view->arena.Base()==base && view->sealed && view->frames &&
           !view->target_depth && !view->processing;
}
}
REX_EXTERN(rex_sub_828644C0){
    // DrawIndexedVertices from DxMesh::DrawFaces
    if(ctx.lr==0x82737f18 && nativeBackBuffer(base) && view->mesh)return;
    __imp__rex_sub_828644C0(ctx,base);
}
REX_EXTERN(rex_sub_828640D0){
    // DrawBatchedNewGfx has already selected the batch's material.
    if(ctx.lr==0x8273f5d4 && nativeBackBuffer(base) && view->batch.object &&
       view->batch.passes && !view->mesh)return;
    __imp__rex_sub_828640D0(ctx,base);
}
REX_EXTERN(rex_sub_82863B70){
    // DrawVerticesUP from DxRnd::DrawRect only. DoPointTests uses
    // separate return addresses, and still reaches the command ring.
    if(ctx.lr==0x82733ab4 && nativeBackBuffer(base))return;
    __imp__rex_sub_82863B70(ctx,base);
}
} // namespace band3::nx2
