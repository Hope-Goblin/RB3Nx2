// SPDX-License-Identifier: GPL-2.0-only
// Standalone C++23 test. Link guest/menu.cpp and guestmem/arena.cpp.
#include "guest/menu_backdrop.h"
#include "guest/menu_load.h"
#include "guest/progress.h"
#include "guestmem/exports.h"
#include <rex/ppc/context.h>
#include <bit>
#include <cassert>
#include <cstdio>
#include <cstring>

using namespace band3::nx2;
static guestmem::Arena arena;
static constexpr uint32_t ui=0x82dfd2b0, screen=0x40002000, name=screen+128;
static unsigned pushes=0,gotos=0,enters=0;
namespace band3::nx2::guestmem {
uint8_t* ServiceBytes(uint8_t* base,uint32_t address,size_t bytes){
    return base==arena.Base()?arena.Translate(address,bytes):nullptr;
}
}
REX_EXTERN(UIManager__PushScreen);
REX_EXTERN(UIScreen__Enter);
REX_EXTERN(SongPreview__Start);
static unsigned previews=0;
REX_EXTERN(__imp__SongPreview__Start){++previews;}
REX_EXTERN(__imp__UIManager__PushScreen){++pushes;}
REX_EXTERN(UIManager__GotoScreenImpl){
    assert(ctx.r3.u32==ui && ctx.r4.u32==screen && !ctx.r5.u64 && !ctx.r6.u64);
    ctx.r3.u64=11;
    ++gotos;
}
REX_EXTERN(__imp__UIScreen__Enter){++enters;}
REX_EXTERN(__imp__LoadMgr__Poll){}
REX_EXTERN(__imp__LoadMgr__PollFrontLoader){}
REX_EXTERN(__imp__BinStream__ReadEndian){}
REX_EXTERN(__imp__SynchronizationEvent__Wait){}
int main(){
    {
        using namespace std::chrono_literals;
        Progress session;
        const auto zero=Progress::Time{};
        assert(session.mark("intro_movie_screen",zero).empty());
        session.begin(zero);
        session.firstMovie(zero+1090ms);
        session.firstMovie(zero+7s);
        auto title=session.mark("intro_movie_screen",zero+30090ms);
        assert(title=="\nElapsed 30090 ms at intro_movie_screen\nFirst decoded movie to intro 29000 ms");
        assert(session.mark("intro_movie_screen",zero+31s)=="\nElapsed 31000 ms at intro_movie_screen");
        session.begin(zero+40s);
        assert(session.mark("intro_movie_screen",zero+41s)=="\nElapsed 1000 ms at intro_movie_screen");
    }
    assert(arena.Reserve());
    assert(PendingMenu(arena)==MenuLoad::none);
    assert(arena.Commit(ui,64) && arena.Commit(screen,256));
    auto put=[](uint32_t addr,uint32_t value){
        value=std::byteswap(value);
        std::memcpy(arena.Translate(addr,4),&value,4);
    };
    auto named=[](const char* label){
        std::strcpy(reinterpret_cast<char*>(arena.Translate(name,64)),label);
    };
    put(ui+0x10,1);put(ui+0x30,0xfffffff0);
    assert(PendingMenu(arena)==MenuLoad::none);
    put(ui+0x30,screen);put(screen+0x18,name);
    named("main_hub_screen");assert(PendingMenu(arena)==MenuLoad::hub);
    named("dx_welcome_screen");assert(PendingMenu(arena)==MenuLoad::welcome);
    named("song_select_enter_screen");assert(PendingMenu(arena)==MenuLoad::songs);
    named("song_select_screen");assert(PendingMenu(arena)==MenuLoad::songs);
    named("song_select_screen_extra");assert(PendingMenu(arena)==MenuLoad::none);
    named("dx_welcome_screen");put(ui+0x10,0);
    assert(PendingMenu(arena)==MenuLoad::none && MenuLoadText(MenuLoad::none).empty());
    constexpr uint32_t dialog=screen+256,panelAddr=screen+384,dir=screen+512;
    constexpr uint32_t focus=screen+1024,button=screen+1100,vbtable=0x82001000;
    assert(arena.Commit(dialog,1024));
    put(ui+0x2c,dialog);put(dialog+0x18,name+64);
    std::strcpy(reinterpret_cast<char*>(arena.Translate(name+64,32)),"first_time_calibration");
    put(dialog+0x30,panelAddr);put(panelAddr+8,dir);
    put(dir+0x1dc,0xfffffff0);
    assert(PendingMenu(arena)==MenuLoad::none);
    put(dir+0x1dc,focus);
    assert(arena.Commit(vbtable,8));
    put(focus+4,vbtable);put(vbtable+4,0x1000);
    assert(PendingMenu(arena)==MenuLoad::none);
    put(vbtable+4,0x78);put(focus+4+0x78+0x18,button);
    auto* option=reinterpret_cast<char*>(arena.Translate(button,32));
    std::strcpy(option,"opt1.btn");
    assert(PendingMenu(arena)==MenuLoad::calibration);
    assert(!IsLoadingMenu(PendingMenu(arena)));
    std::strcpy(option,"opt2.btn");
    assert(PendingMenu(arena)==MenuLoad::continueSelected);
    // A pending destination takes priority over the outgoing dialog.
    put(ui+0x10,1);
    assert(PendingMenu(arena)==MenuLoad::welcome);
    named("main_hub_screen");
    assert(PendingMenu(arena)==MenuLoad::hub);
    // TU5 circular list. Skip optional nodes and panels already through loading.
    constexpr uint32_t head=screen+0x28,n1=screen+1536,n2=n1+16,n3=n2+16;
    constexpr uint32_t panel=screen+2048,tag=screen+2400;
    assert(arena.Commit(n1,1024));
    char line[96]{};
    auto describe=[&](){DescribePendingPanel(arena,line);return std::string_view(line);};
    put(head,head);assert(describe()=="  no pending panel");
    put(head,0xfffffff8);assert(describe()=="  panel list unavailable");
    put(head,n1);put(n1,n1);assert(describe()=="  panel list unavailable"); // bounded cycle
    put(n1,n2);put(n1+8,0xfffffff8);put(n1+12,0x01000000);
    put(n2,n3);put(n2+8,panelAddr);put(n2+12,0x01000100);put(panelAddr+0x20,1);
    put(n3,head);put(n3+8,0xfffffff8);put(n3+12,0x01000100);
    assert(describe()=="  panel list unavailable");
    put(n3+8,panel);put(panel+4,0x90000000);
    assert(describe()=="  pending panel=unnamed loader=absent");
    put(panel+4,vbtable);put(panel+4+0x78+0x18,tag);
    auto* label=reinterpret_cast<char*>(arena.Translate(tag,48));
    std::memset(label,'a',48);
    assert(describe()=="  pending panel=unnamed loader=absent");
    std::strcpy(label,"invalid\nname");
    assert(describe()=="  pending panel=unnamed loader=absent");
    std::strcpy(label,"main_hub_panel");
    put(panel+0x0c,0xfffffff0);
    assert(describe()=="  pending panel=main_hub_panel loader=invalid");
    put(panel+0x0c,dir);
    assert(describe()=="  pending panel=main_hub_panel loader=present");
    put(panel+0x20,2);
    assert(describe()=="  no pending panel");
    put(panel+0x20,0);
    std::puts("PASS pending panel, loader presence, bounded corrupt lists and invalid names");
    for(auto state:{2u,3u}){put(ui+0x10,state);assert(PendingMenu(arena)==MenuLoad::none);}
    put(ui+0x10,0);
    std::strcpy(option,"opt2.btn_extra");
    assert(PendingMenu(arena)==MenuLoad::none);
    put(focus+4+0x78+0x18,0xfffffff0);
    assert(PendingMenu(arena)==MenuLoad::none);
    MenuRefresh refresh{};
    const auto t=MenuRefresh::Clock::now();
    using namespace std::chrono_literals;
    MenuTiming timing{};
    timing.observe(MenuLoad::calibration,100,t);
    timing.observe(MenuLoad::continueSelected,150,t+7s);
    assert(timing.seconds==7 && timing.firstSwap==100 && timing.reportedContinue);
    timing.observe(MenuLoad::calibration,152,t+8s);
    timing.observe(MenuLoad::continueSelected,156,t+9s);
    assert(timing.lastReport==7);
    timing.observe(MenuLoad::hub,175,t+10s);
    assert(!timing.seconds && !timing.reportedContinue && timing.firstSwap==175);
    put(ui+0x10,1);
    timing.observe(MenuLoad::hub,220,t+24s,&arena);
    assert(timing.lastReport==0);
    timing.observe(MenuLoad::hub,222,t+25s,&arena);
    assert(timing.lastReport==15);
    timing.observe(MenuLoad::hub,535,t+62s,&arena);
    put(ui+0x10,0);
    assert(timing.seconds==52 && timing.lastReport==52);
    timing.observe(MenuLoad::welcome,540,t+63s);
    assert(!timing.seconds && timing.firstSwap==540);
    timing.observe(MenuLoad::none,541,t+64s);
    assert(timing.menu==MenuLoad::none && !timing.firstSwap);
    ObserveMenuLoad(MenuLoad::hub,13,arena);
    assert(menuTiming.menu==MenuLoad::hub);
    ResetMenuLoad();
    assert(menuTiming.menu==MenuLoad::none && !menuTiming.firstSwap);
    assert(!refresh.reuse(MenuLoad::continueSelected,t));
    assert(!refresh.reuse(MenuLoad::continueSelected,t));
    std::puts("PASS calibration focus, pending menu priority, elapsed seconds and session reset");
    assert(!refresh.reuse(MenuLoad::hub,t));
    assert(refresh.reuse(MenuLoad::hub,t) && refresh.reuse(MenuLoad::hub,t));
    assert(!refresh.reuse(MenuLoad::hub,t));
    assert(!refresh.reuse(MenuLoad::welcome,t));
    assert(!refresh.reuse(MenuLoad::welcome,t+MenuRefresh::interval));
    assert(!refresh.reuse(MenuLoad::none,t));
    PPCContext c{};
    c.r3.u64=ui;c.r4.u64=screen;c.r5.u64=1;c.r6.u64=2;
    UIManager__PushScreen(c,arena.Base());
    assert(pushes==1 && !gotos);
    put(ui+0x10,3);
    UIManager__PushScreen(c,arena.Base());
    assert(pushes==1 && gotos==1 && c.r3.u32==ui && c.r5.u64==1 && c.r6.u64==2);
    c.r4.u64=0;
    UIManager__PushScreen(c,arena.Base());
    assert(pushes==2 && gotos==1);
    c.r3.u64=screen;
    UIScreen__Enter(c,arena.Base());
    assert(enters==1);
    auto enter=[&](const char* label){
        named(label);
        UIScreen__Enter(c,arena.Base());
        return activeBackdrop;
    };
    const auto title=enter("splash_screen");
    assert(MenuGpuEligible(title) && MenuWorldAnimated(title));
    const auto calibration=enter("first_time_calibration");
    assert(calibration!=title && MenuGpuEligible(calibration) && !MenuWorldAnimated(calibration));
    for(auto label:{"main_hub_screen","dx_welcome_screen","song_select_screen","part_difficulty_screen"}){
        const auto mode=enter(label);
        assert(MenuGpuEligible(mode) && MenuWorldAnimated(mode));
    }
    for(auto label:{"preloading_screen","game_screen","intro_movie_screen","sync_audio_screen",""}){
        const auto mode=enter(label);
        assert(!MenuGpuEligible(mode) && !MenuWorldAnimated(mode));
    }
    // Screens without a rule of their own, such as the lit band shots before
    // and after a song, get the device renderer rather than the compositor.
    const auto entries=backdropSerial;
    for(auto label:{"tv3_a_screen","coop_endgame_screen","splash_screen_extra"}){
        const auto mode=enter(label);
        assert(mode==Backdrop::scene && MenuGpuEligible(mode) && MenuWorldAnimated(mode));
    }
    assert(backdropSerial==entries+3);
    fastMenus=false;
    assert(enter("tv3_a_screen")==Backdrop::off);
    assert(enter("splash_screen")==Backdrop::off && enter("first_time_calibration")==Backdrop::off);
    fastMenus=true;
    std::puts("PASS GPU title scenery, calibration isolation, live menus and mode fallback");
    c.lr=0x8253bda0;
    c.r4.u64=name;
    for(unsigned i=0;i<12;++i)SongPreview__Start(c,arena.Base());
    assert(previews==12 && c.r3.u32==screen && c.r4.u32==name && c.lr==0x8253bda0);
    songPreviews=false; // no-previews.flag
    for(unsigned i=0;i<12;++i)SongPreview__Start(c,arena.Base());
    assert(previews==12 && c.r3.u32==screen && c.r4.u32==name && c.lr==0x8253bda0);
    previews=0;
    c.lr=0x8253ad54; // ClearSongPreview must still cancel a pending request.
    SongPreview__Start(c,arena.Base());
    assert(previews==1);
    c.lr=0x827a5b54; // Other preview clients keep the title implementation.
    SongPreview__Start(c,arena.Base());
    assert(previews==2);
    songPreviews=true;
    std::puts("PASS library auto-preview policy, clear dispatch and independent requests");
    std::puts("PASS pending pop, menu load detection, refresh bounds and guest dispatch");
}
