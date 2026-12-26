// SPDX-License-Identifier: GPL-2.0-only
#include "dispatch.h"
#include "module_layout.h"
#include "guest_fingerprint.h"
#include "sync.h"
#include "heap.h"
#include "events.h"
#include "profile.h"
#include "notify.h"
#include "content.h"
#include "save_data.h"
#include "xam_input.h"
#include "song_ids.h"
#include "ke_events.h"
#include "workers.h"
#include "threads.h"
#include "video.h"
#include "system_alloc.h"
#include "modules.h"
#include "xmp.h"
#include "checksum.h"
#include "scene.h"
#include "progress.h"
#include "effect_idle.h"
#include "audio_mdct.h"
#include "menu_backdrop.h"
#include <cstdlib>
#include "../startup_log.h"
#include "files.h"
#include "../image/xam.h"
#include "xaudio.h"
#include "xma.h"
#include "../guestmem/exports.h"
#include "../image/xex.h"
#include "../image/metadata.h"
#include "../rexfs/mount.h"
#include <rex/ppc/context.h>
#include <rex/system/mmio_handler.h>
#include <array>
#include <bit>
#include <cfenv>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <memory>
#include <cstdio>
#include <algorithm>
#include <vector>

extern "C" bool band3_start_input();
extern "C" void band3_finish_input();
extern "C" void band3_stop_polling();
extern "C" void band3_finish_scenes();
extern "C" void band3_reset_crt_strings();
extern "C" void band3_reset_xam_activity();
#ifdef BAND3_NX2_FULL_HOST
extern "C" void nx2_trace_base(uint8_t*);
#endif
namespace band3::nx2 {
namespace {
using U=uint32_t;
constexpr U pcr=0x70001000,threadObject=0x70002000,threadTLS=0x70003000;
constexpr U stack=0x71000000,staticTLS=0x70010000,wrapper=0x70004000;
constexpr U process=0x70000000,table=image::kImageBase+image::kImageSize;
constexpr size_t tableBytes=layout::slots*sizeof(PPCFunc*);
static_assert(layout::base==image::kCodeBase);
static_assert(tableBytes==(image::kCodeSize+65536u)*2);
guestmem::Arena* active=nullptr;
PPCContext* running=nullptr;
bool mixerStarted=false;
void mixLoop(PPCContext& ctx,uint8_t*){
    while(true){
        if(PumpXAudio(ctx)<0)throw std::runtime_error("Audio render client stopped");
        // A 256-sample block is about 5.33 ms. Sleep between service calls
        // without blocking other producers for either a frame or an event.
        YieldMixer(ctx.r13.u32);
    }
}
bool serviceDevices(){
    const bool interrupt=ServiceVblank();
    if(!mixerStarted && AudioClientReady()){
        mixerStarted=true;
        StartMixer(mixLoop);
        return true;
    }
    return interrupt;
}
struct Notification{U routine,priority;};
std::vector<Notification> termination;
U interruptRoutine=0,interruptData=0;
bool gpuInterrupt(U source,U cpu){
    if(!running || !active || !interruptRoutine || cpu>=6)return false;
    auto* worker=WorkerContext();
    PPCContext callback=worker?*worker:*running;
    auto* p=active->Translate(callback.r13.u32,0x110);
    if(!p || callback.r1.u32<0x4000 || !active->Translate(callback.r1.u32-0x4000,0x4000))return false;
    struct Restore{
        uint8_t* p;uint8_t irql,cpu;
        ~Restore(){p[0x18]=irql;p[0x10c]=cpu;}
    } restore{p,p[0x18],p[0x10c]};
    p[0x18]=2;
    p[0x10c]=uint8_t(cpu);
    callback.r1.u64-=256;
    callback.r3.u64=source;
    callback.r4.u64=interruptData;
    rex::runtime::ResolveIndirectFunction(interruptRoutine)(callback,active->Base());
    return true;
}
void notifyExit(){
    // Finish only on a clean return. A diagnostic stop may leave the guest
    // partially initialized, so never run cleanup functions in that case.
    auto pending=std::move(termination);
    std::stable_sort(pending.begin(),pending.end(),[](auto a,auto b){return a.priority>b.priority;});
    for(auto item:pending){
        PPCContext ctx=*running;
        ctx.r3.u64=0;
        rex::runtime::ResolveIndirectFunction(item.routine)(ctx,active->Base());
    }
}
std::string hexAddress(U address){
    char buf[16]{};
    std::snprintf(buf,sizeof buf,"0x%08x",unsigned(address));
    return buf;
}
unsigned phases=0;
bool validAudio(U address,size_t size,bool){
    return active && active->Translate(address,size);
}
void require(bool ok,const char* why){if(!ok)throw std::runtime_error(why);}
bool matchingFile(const std::filesystem::path& path){
    // Compare to the exact local build input. This detects version mismatches.
    // It is not a cryptographic authentication mechanism.
    auto f=rexfs::Mount(path.parent_path()).Open("default.xex");
    if(!f || f->size()!=layout::fileSize)return false;
    std::array<uint8_t,16384> buf;
    uint64_t fingerprint=14695981039346656037ull;
    for(size_t offset=0;offset<f->size();){
        const auto n=std::min(buf.size(),f->size()-offset);
        size_t got=0;
        if(!f->Read(offset,buf.data(),n,&got) || got!=n)return false;
        for(size_t i=0;i<n;++i)fingerprint=(fingerprint^buf[i])*1099511628211ull;
        offset+=n;
    }
    return fingerprint==layout::fingerprint;
}
struct Startup {
    guestmem::Arena arena;
    PPCContext ctx{};
    std::unique_ptr<rex::runtime::MMIOHandler> mmio;
    bool meta=false,heap=false,memory=false,sync=false,input=false,audio=false,xma=false;
    bool events=false,files=false,xam=false,content=false;
    bool profile=false,notify=false,kernelEvents=false,workers=false;
    bool threads=false,video=false,alloc=false,modules=false;
    bool scene=false,ring=false,xmp=false,checksums=false;
    std::fenv_t env{};
    bool saved=std::fegetenv(&env)==0;
    ~Startup(){
        if(workers)UnbindWorkers();
        if(scene){
            try{startupLog.note(EffectSummary()+"\n"+AudioMdctSummary());}catch(...){}
            progress.extra=nullptr;
            ResetEffectIdle(false);
            ResetAudioMdct(false);
        }
        if(memory)UnbindSongIds();
        if(kernelEvents)UnbindKeEvents();
        running=nullptr;
        mixerStarted=false;
        interruptRoutine=interruptData=0;
        termination.clear();
        if(audio)UnbindXAudio();
        active=nullptr;
        band3_stop_polling();
        band3_reset_crt_strings();
        try{band3_finish_scenes();}catch(...){}
        band3_reset_xam_activity();
        if(input){try{band3_finish_input();}catch(...){}}
        if(ring)UnbindRing();
        if(scene)UnbindScene();
        if(xmp)UnbindXmp();
        if(checksums)UnbindChecksums();
        if(video)UnbindVideo();
        if(threads)UnbindThreads();
        if(files)UnbindFiles();
        if(content)UnbindContent();
        saves::Close();
        if(notify)UnbindNotify();
        if(profile)UnbindProfile();
        if(events)UnbindEvents();
        if(sync && !UnbindSync())DiscardStoppedThreads();
        if(memory)guestmem::Unbind();
        if(xma)UnbindXma();
        if(alloc)UnbindSystemAlloc();
        if(heap)UnbindHeap();
        if(modules)UnbindModules();
        if(xam)image::UnbindXam();
        if(meta)image::UnbindMetadata();
        if(saved)std::fesetenv(&env);
    }
    PPCFunc* prepare(const std::filesystem::path& file){
        require(matchingFile(file),"The executable differs from the local build");
        startupLog.note("Executable matched. Reserving 2.75 GiB for the runtime");
        require(arena.Reserve(),"Need 2.75 GiB of contiguous application memory");
        startupLog.note("Memory reserved. Loading title image");
        require(arena.Commit(image::kImageBase,image::kImageSize+tableBytes),"Image allocation failed");
        auto* start=arena.Translate(image::kImageBase,image::kImageSize);
        auto loaded=image::Stage(file,std::as_writable_bytes(std::span(start,image::kImageSize)));
        require(bool(loaded),image::Describe(loaded.error));
        require(loaded.info.stack_size==0x40000 && loaded.info.tls_slots==64,"Unexpected thread layout");
        startupLog.note("Loaded "+std::to_string(loaded.info.image_size)+" bytes from the matching title image");
        auto* funcs=reinterpret_cast<PPCFunc**>(arena.Translate(table,tableBytes));
        require(funcs && InstallMainDispatch({funcs,layout::slots}),"Invalid dispatch table");
        auto* entry=rex::runtime::ResolveIndirectFunction(loaded.info.entry_point);
        require(entry==funcs[(loaded.info.entry_point-layout::base)/4],"Entry mapping mismatch");
        require(arena.Commit(process,0x20000) && arena.Commit(stack,loaded.info.stack_size),
                "Thread allocation failed");
        require(meta=image::BindMetadata(arena,file),"Module metadata unavailable");
        require(xam=image::BindXam(arena),"Execution ID unavailable");
        require(modules=BindModules(arena,file.parent_path()),"Module registry unavailable");
        require(heap=BindHeap(arena),"CRT heap unavailable");
        require(alloc=BindSystemAlloc(arena),"System allocator unavailable");
        mmio=rex::runtime::MMIOHandler::Install(arena.Base(),arena.Base()+guestmem::kPhysicalBase,
                        arena.Base()+guestmem::kArenaBytes,nullptr,nullptr,nullptr,nullptr);
        require(bool(mmio),"MMIO initialization failed");
        require(xma=BindXma(arena,*mmio),"XMA audio device unavailable");
        require(memory=guestmem::Bind(arena),"Memory service unavailable");
        BindSongIds(arena);
        require(sync=BindSync(arena,process,loaded.info.tls_slots),"Sync service unavailable");
        require(events=BindEvents(arena),"Event service unavailable");
        {
            const auto beside=startupLog.path.parent_path();
            std::error_code flagError;
            const bool enabled=!std::filesystem::exists(beside/"no-saves.flag",flagError);
            saves::connectedPads=[]{
                uint32_t mask=0;
                for(uint32_t pad=0;pad<4;++pad){
                    uint8_t state[16];
                    if(!band3_nx2_xam_input(Band3InputOp::State,pad,0,state,sizeof state))mask|=1u<<pad;
                }
                return mask;
            };
            const bool ready=saves::Open(beside/"saves",enabled);
            startupLog.note(ready?"Local saves ready, signed in as "+saves::OnPad(0)->name:
                enabled?"Local saves unavailable. Check that the card can be written":
                        "Local saves disabled by no-saves.flag");
        }
        require(content=BindContent(arena),"Content service unavailable");
        require(notify=BindNotify(arena),"Notification service unavailable");
        require(profile=BindProfile(arena),"Offline user service unavailable");
        require(files=BindFiles(arena,file.parent_path()),"Title file mount unavailable");
        require(RegisterSyncThread(pcr,threadObject,threadTLS),"Cannot create title thread");
        require(threads=BindThreads(arena),"Thread binding failed");
        require(kernelEvents=BindKeEvents(arena),"Kernel event service unavailable");
        {
            // The title never sees the difference. The flag restores turns
            // on one core for comparison.
            std::error_code flagError;
            bool parallel=!std::filesystem::exists(startupLog.path.parent_path()/"serial-workers.flag",flagError);
#ifdef BAND3_NX2_FULL_HOST
            if(std::getenv("NX2_TEST_SERIAL_AUDIO"))parallel=false;
#endif
            AllowParallelWorkers(parallel);
            startupLog.note(parallel?"Audio, movie and archive workers run beside the title":
                                     "Every worker takes turns with the title by serial-workers.flag");
        }
        {
            std::error_code flagError;
            songPreviews=!std::filesystem::exists(startupLog.path.parent_path()/"no-previews.flag",flagError);
            startupLog.note(songPreviews?"Song previews play in the library":"Song previews are off by no-previews.flag");
        }
        require(workers=BindWorkers(arena),"Worker scheduler unavailable");
        require(video=BindVideo(arena),"Display binding failed");
        auto* thread=arena.Translate(threadObject,0xab0);
        thread[0x72]=1;
        thread[0x73]=1;
        const auto be=std::byteswap(staticTLS);
        std::memcpy(arena.Translate(pcr,sizeof be),&be,sizeof be);
        ctx.fpscr.InitHost();
        ctx.r1.u64=stack+loaded.info.stack_size-256;
        ctx.r13.u64=pcr;

        require(xmp=BindXmp(arena),"Music policy service unavailable");
        require(checksums=BindChecksums(arena),"File checksum service unavailable");
        require(scene=BindScene(arena),"Scene binding failed");
        bool allowIdle=fastMenus;
#ifdef BAND3_NX2_FULL_HOST
        if(std::getenv("NX2_TEST_KEEP_EFFECTS"))allowIdle=false;
#endif
        ResetEffectIdle(allowIdle);
        ResetAudioMdct(allowIdle);
        progress.extra=[](){return EffectSummary()+"\n"+AudioMdctSummary();};
        require(ring=BindRing(arena,*mmio,{.swap=PresentScene,.interrupt=gpuInterrupt}),"GPU ring binding failed");
        SetWorkerVblank(serviceDevices);
        require(input=band3_start_input(),"Input driver handoff failed");
        active=&arena;
        require(audio=BindXAudio(arena.Base(),validAudio,wrapper),"Audio binding failed");
        startupLog.note("Registered "+std::to_string(layout::count)+" slots. Starting entry "+hexAddress(loaded.info.entry_point));
        return entry;
    }
};
} // namespace
// X_EX_TITLE_TERMINATE_REGISTRATION and callback ABI follow ReXGlue 0.10.1.
REX_EXTERN(__imp__ExRegisterTitleTerminateNotification){
    require(active && active->Base()==base,"Title registration outside session");
    auto* p=active->Translate(ctx.r3.u32,16);
    require(p && !(ctx.r3.u32&3),"Invalid title termination registration");
    U values[2];
    std::memcpy(values,p,sizeof values);
    const U address=std::byteswap(values[0]);
    if(ctx.r4.u32){
        rex::runtime::ResolveIndirectFunction(address);
        termination.push_back({address,std::byteswap(values[1])});
    }else{
        auto it=std::find_if(termination.begin(),termination.end(),[=](auto n){return n.routine==address;});
        if(it!=termination.end())termination.erase(it);
    }
}
REX_EXTERN(__imp__VdSetGraphicsInterruptCallback){
    require(active && active->Base()==base,"GPU callback outside session");
    if(ctx.r3.u32)rex::runtime::ResolveIndirectFunction(ctx.r3.u32);
    SetRingDevice(ctx.r3.u32?ctx.r4.u32:0);
    interruptRoutine=ctx.r3.u32;
    interruptData=ctx.r4.u32;
}
extern "C" void band3_phase(unsigned i,const char* name) noexcept {
    if(running && i>=8){progress.initialized(i-8,name);return;}
    if(!running || i>=8 || (phases & (1u<<i)))return;
    phases|=1u<<i;
    try{startupLog.note(std::string("Entered ")+name);}catch(...){}
}
std::string BootImage(const std::filesystem::path& file){
    if(active)return "A guest is already running";
#ifdef BAND3_NX2_FULL_HOST
    // Windows runner writes only to its own working directory.
    startupLog.path="host-startup.log";
    std::ofstream(startupLog.path,std::ios::trunc).close();
#endif
    progress.begin();
    startupLog.note("RB3Nx2 0.29.0 startup");
    Startup session;
    try{
        auto* entry=session.prepare(file);
        phases=0;
        running=&session.ctx;
#ifdef BAND3_NX2_FULL_HOST
        nx2_trace_base(session.arena.Base());
#endif
        entry(session.ctx,session.arena.Base());
        startupLog.note("Guest returned "+std::to_string(session.ctx.r3.u32));
        notifyExit();
        return "Title returned to the launcher";
    }catch(const std::exception& e){
#ifdef BAND3_NX2_FULL_HOST
        auto& c=session.ctx;
        std::printf("Stop registers %08x %08x %08x %08x %08x %08x %08x %08x\n",
            c.r3.u32,c.r4.u32,c.r5.u32,c.r6.u32,c.r7.u32,c.r8.u32,c.r9.u32,c.r10.u32);
#endif
        startupLog.note("Stopped at guest LR "+hexAddress(session.ctx.lr)+". "+e.what());
        return std::string("Stopped. ")+e.what();
    }catch(...){
        startupLog.note("Unexpected exception during startup");
        return "Unexpected startup exception";
    }
}
} // namespace band3::nx2
