// SPDX-License-Identifier: GPL-2.0-only
// libounce application entry of RB3Nx2, the Switch 2 port of slopband3.
#include <switch.h>
#include "audio.h"
#include "guest_entry.h"
#include "guest/menu_load.h"
#include "guest/menu_backdrop.h"
#include "screen.h"
#include "load_panel.h"
#include "scanout.h"
#include "gpu/display.h"
#include "startup_log.h"
#include <algorithm>
#include "launcher.h"
#include "src/Input/player_slots.h"
#include <stdexcept>
#include "rex_input.h"
#include "rextimer/timer_queue_switch2.h"
#include <rex/chrono/clock.h>
#include "src/process_info.h"
#include "src/Launcher/launcher_platform.h"
#include <chrono>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <vector>

extern "C" const band3::nx2::GpuDisplay* band3_try_display() __attribute__((weak));

namespace {
using Clock=rex::chrono::Clock;
Framebuffer* activeFramebuffer=nullptr;
Framebuffer fb{};
const band3::nx2::GpuDisplay* gpuDisplay=nullptr;
std::vector<uint32_t> surface;
bool softwareDisplay(){
    using namespace band3::nx2;
    if(activeFramebuffer)return true;
    fb={};
    auto rc=framebufferCreate(&fb,nwindowGetDefault(),1280,720,PIXEL_FORMAT_RGBA_8888,2);
    if(R_FAILED(rc)){startupLog.note("Framebuffer creation failed "+std::to_string(rc));return false;}
    rc=framebufferMakeLinear(&fb);
    if(R_FAILED(rc)){startupLog.note("Linear framebuffer setup failed");framebufferClose(&fb);return false;}
    activeFramebuffer=&fb;
    startupLog.note("Software display active");
    return true;
}
// A driver failure closes its swapchain before reacquiring the window.
// Keep the launcher's CPU image available for immediate recovery.
bool tryPresent(const uint32_t* data,uint32_t w,uint32_t h,band3::nx2::DisplayRect rect){
    if(!gpuDisplay)return false;
    if(gpuDisplay->present(data,w,h,rect))return true;
    gpuDisplay->close();
    gpuDisplay=nullptr;
    band3::nx2::vulkanDisplayActive=false;
    if(!softwareDisplay())throw std::runtime_error("Cannot recover software display");
    return false;
}
band3::nx2::ScanoutBlit blit;
// Guest workers take turns on the same frame path. Keep swap times separate
// from launcher FPS and omit boot time before the first guest submission.
struct PresentationStats {
    uint64_t start{},acquire{},copy{},submit{};
    unsigned frames{};
    void sample(uint64_t before,uint64_t ready,uint64_t copied,uint64_t end) noexcept {
        if(!frames)start=before;
        acquire+=ready-before;
        copy+=copied-ready;
        submit+=end-copied;
        if(++frames<300)return;
        auto hundredths=[&](uint64_t ticks){
            return unsigned((armTicksToNs(ticks)+frames*5000ull)/(frames*10000ull));
        };
        const auto elapsed=armTicksToNs(end-start);
        const auto rate=elapsed?unsigned((frames*10'000'000'000ull+elapsed/2)/elapsed):0;
        const auto a=hundredths(acquire),b=hundredths(copy),c=hundredths(submit);
        char line[156]{};
        std::snprintf(line,sizeof(line),
            "Display 300 swaps, %u.%u FPS, mean ms acquire %u.%02u, blit %u.%02u, submit %u.%02u",
            rate/10,rate%10,a/100,a%100,b/100,b%100,c/100,c%100);
        *this={};
        try{band3::nx2::startupLog.note(line);}catch(...){}
    }
} stats;
std::array<int,4> guestInstruments{1,1,1,1};
double Now(){return double(Clock::QueryGuestTickCount())/double(Clock::guest_tick_frequency());}
}
extern "C" void band3_install_module() __attribute__((weak));
extern "C" void band3_refresh_input(){
    using namespace band3::nx2;
    PublishPads(PollGamePads(&guestInstruments,StageChords()),guestInstruments);
}
extern "C" bool band3_poll_display(){
    if((!activeFramebuffer && !gpuDisplay) || !appletMainLoop())return false;
    if(appletGetFocusState()==AppletFocusState_Background)return false;
    // Read the live exit chord. Only guest input polls consume button edges.
    band3::nx2::SampleGamePads();
    constexpr auto stop=band3::input::xbox::kStart|band3::input::xbox::kBack;
    for(const auto& pad:band3::nx2::Pads()){
        if(pad.connected && (pad.buttons&stop)==stop)
            throw std::runtime_error("Returned to launcher with Plus and Minus");
    }
    return true;
}
extern "C" bool band3_present_scaled(const uint32_t* rgba,uint32_t w,uint32_t h,
                                      band3::nx2::DisplayRect rect,band3::nx2::MenuLoad loading){
    if(!blit.valid(w,h,rect) || !band3_poll_display())return false;
    u32 stride=0;
    const auto before=armGetSystemTick();
    if(gpuDisplay && loading==band3::nx2::MenuLoad::none){
        if(tryPresent(rgba,w,h,rect)){
            stats.sample(before,before,before,armGetSystemTick());
            return true;
        }
        // A failed GPU-only frame has no host pixels. Continue with the
        // next fully software frame instead of aborting the guest.
        if(!rgba)return true;
    }
    if(!rgba)return false;
    const bool upload=gpuDisplay!=nullptr;
    if(upload)stride=1280*4;
    auto* dest=upload?surface.data():static_cast<uint32_t*>(framebufferBegin(activeFramebuffer,&stride));
    if(!dest)return false;
    const auto ready=armGetSystemTick();
    const bool ok=!(stride&3) && blit.write(rgba,w,h,rect,dest,stride/4);
    if(ok && loading!=band3::nx2::MenuLoad::none){
        using namespace band3::nx2;
        // Overlay only the final scanout. Don't feed UI into post history.
        const Canvas screen{dest,int(stride/4)};
        LoadPanel{screen}.draw(MenuLoadText(loading),IsLoadingMenu(loading),menuTiming.seconds,
                               double(armTicksToNs(armGetSystemTick()))*1e-9);
    }
    const auto copied=armGetSystemTick();
    if(upload){
        if(ok && !tryPresent(dest,1280,720,{}))
            return band3_present_scaled(dest,1280,720,{},band3::nx2::MenuLoad::none);
    }else framebufferEnd(activeFramebuffer);
    if(ok)stats.sample(before,ready,copied,armGetSystemTick());
    return ok;
}
extern "C" bool band3_present_frame(const uint32_t* rgba,uint32_t w,uint32_t h){
    return band3_present_scaled(rgba,w,h,{},band3::nx2::MenuLoad::none);
}
int main(int argc,char** argv){
    using namespace band3::nx2;
    // Used only without a path from the loader. Older versions had other names.
    std::filesystem::path root="sdmc:/switch/rb3nx2";
    for(const char* older:{"sdmc:/switch/bandswitch","sdmc:/switch/slopband3"})
        if(std::error_code ec;!std::filesystem::is_directory(root,ec) && std::filesystem::is_directory(older,ec))root=older;
    band3::CaptureProcessArgs(argc,argv);
    if(auto path=band3::ProcessExecutable(); !path.empty()){
        auto ext=path.extension().string();
        for(auto& c:ext)if(c>='A' && c<='Z')c+=('a'-'A');
        if(path.string().starts_with("sdmc:/") && path.has_filename()
            && ext==".nro" && path.parent_path().has_filename())root=path.parent_path();
    }
    // Standard launcher locations do not guarantee a writable working directory.
    if(band3_install_module)band3_install_module();
    startupLog.begin(root,module!=nullptr);
    if(module && band3_try_display)gpuDisplay=band3_try_display();
    vulkanDisplayActive=gpuDisplay!=nullptr;
    if(gpuDisplay)surface.resize(1280u*720u);
    else if(!softwareDisplay())return 1;
    int status=0;
    const auto now_ns=[] {
        const uint64_t t=Clock::QueryHostTickCount(), hz=Clock::QueryHostTickFrequency();
        return int64_t((t/hz)*1'000'000'000ull + ((t%hz)*1'000'000'000ull)/hz);
    };
    try{
        Clock::set_guest_tick_frequency(module?50'000'000:48'000);
        InitPads();
        Launcher app(root);
        bool run=true;
        double rate=0, mark=Now();
        int frames=0;
        int display_mode=-1;
        unsigned display_hz=0;
        while(run && appletMainLoop()){
            const auto start=now_ns();
            const double now=Now();
            if(appletGetFocusState()==AppletFocusState_Background){
                app.Suspend();
                band3::pacing::SleepFor(50'000'000);
                mark=Now();frames=0;display_mode=-1;
                continue;
            }
            const int mode=int(appletGetOperationMode());
            if(mode!=display_mode){
                display_mode=mode;
                display_hz=band3::launcher::DisplayRefresh(nwindowGetDefault()).num;
            }
            for(auto a:PollPads(now)){
                if(!app.Handle(a,now)){run=false;break;}
            }
            if(!run)break;
            u32 stride=0;
            if(gpuDisplay)stride=1280u*4u;
            auto* pix=gpuDisplay?surface.data():static_cast<uint32_t*>(framebufferBegin(&fb,&stride));
            if(!pix){startupLog.note("Failed to acquire a launcher framebuffer");status=3;break;}
            if(stride<1280*4 || stride%4){
                if(!gpuDisplay)framebufferEnd(&fb);
                startupLog.note("Invalid launcher framebuffer stride");
                status=4;break;
            }
            try {
                app.Paint({pix,int(stride/4)},now,mode==AppletOperationMode_Console,rate,display_hz);
            }catch(...){if(!gpuDisplay)framebufferEnd(&fb);throw;}
            if(gpuDisplay){
                if(!tryPresent(pix,1280,720,{}))continue;
            }else framebufferEnd(&fb);
            if(app.Pending()){
                for(int i=0;i<4;++i)guestInstruments[i]=app.Instrument(i);
                stats={};
                app.StartPending();
                mark=Now();frames=0;
                continue;
            }
            // Sleep only if presentation did not already pace this frame.
            const int64_t remaining=16'666'667-(now_ns()-start);
            if(remaining>0)band3::pacing::SleepFor(remaining);
            ++frames;
            if(now-mark>=0.5){rate=frames/(now-mark);frames=0;mark=now;}
        }
    }catch(const std::exception& e){
        startupLog.note(e.what());
        std::fprintf(stderr,"RB3Nx2: %s\n",e.what());status=5;
    }
    rex::thread::ShutdownTimerQueue();
    CloseLauncherInput();
    if(gpuDisplay)gpuDisplay->close();
    if(activeFramebuffer)framebufferClose(activeFramebuffer);
    activeFramebuffer=nullptr;
#ifdef __SWITCH2__
    // A thread still waiting in the USB service must not outlive this code.
    if(!band3::nx2::ClosePads())svcExitProcess();
#endif
    return status;
}
