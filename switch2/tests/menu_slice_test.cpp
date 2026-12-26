// SPDX-License-Identifier: GPL-2.0-only
// Standalone C++23 test. Link guest/menu.cpp and guestmem/arena.cpp.
#include "guest/menu_backdrop.h"
#include "guest/menu_load.h"
#include "guest/load_audio.h"
#include "guest/load_pace.h"
#include "guest/progress.h"
#include "guestmem/exports.h"
#include <rex/ppc/context.h>
#include <bit>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <thread>

using namespace band3::nx2;
using U=uint32_t;
static constexpr U ui=0x82dfd2b0,mgr=0x82e06e38,caller=0x825102e8;
static constexpr U splash=0x40001000;
static constexpr U stream=0x40004000,vt=0x82001000,data=stream+2600,dst=stream+3600;
static guestmem::Arena arena;
static unsigned calls=0;
static float seen=0;
static bool overrideLimit=false,fail=false;
static void put(U addr,U value){
    const U be=std::byteswap(value);
    std::memcpy(arena.Translate(addr,4),&be,4);
}
static void setLimit(float ms){put(mgr+16,std::bit_cast<U>(ms));}
static float limit(){return std::bit_cast<float>(MenuWord(arena.Translate(mgr+16,4)));}
namespace band3::nx2::guestmem {
uint8_t* ServiceBytes(uint8_t* base,uint32_t address,size_t bytes){
    return base==arena.Base()?arena.Translate(address,bytes):nullptr;
}
}
REX_EXTERN(LoadMgr__Poll);
REX_EXTERN(LoadMgr__PollFrontLoader);
extern "C" void band3_stage_objects();
static constexpr U syncCaller=0x827bf668;
static unsigned jobs=0;
static bool nestedJob=false,failJob=false,pollInsideSlice=false;
REX_EXTERN(__imp__LoadMgr__PollFrontLoader){
    ++jobs;
    if(nestedJob){
        nestedJob=false;
        LoadMgr__PollFrontLoader(ctx,base);
    }
    if(failJob)throw 2;
    ctx.r3.u64=0x123456789abcdef0ull;
    ctx.r12.u64=0x9876543210fedcbaull;
    ctx.lr=0x827bf348;
}
REX_EXTERN(SynchronizationEvent__Wait);
static U waitCount=0,waitMs=0,waitEvent=0;
REX_EXTERN(__imp__SynchronizationEvent__Wait){
    ++waitCount;
    waitMs=ctx.r4.u32;
    waitEvent=ctx.r3.u32;
    ctx.r3.u64=1;
}
REX_EXTERN(__imp__UIManager__PushScreen){}
REX_EXTERN(__imp__SongPreview__Start){}
REX_EXTERN(BinStream__ReadEndian);
static U originalReads{};
static bool emulateRead{},miscompare{};
static PPCContext* request{};
REX_EXTERN(__imp__BinStream__ReadEndian){
    ++originalReads;
    if(!emulateRead)return;
    const U s=ctx.r3.u32,dst=ctx.r4.u32,n=ctx.r5.u32;
    auto get=[](U addr){return MenuWord(arena.Translate(addr,4));};
    const U pos=get(s+2212),src=get(s+2124)+pos,total=get(s+2228);
    std::memmove(arena.Translate(dst,n),arena.Translate(src,n),n);
    put(s+2212,pos+n);put(s+2228,total+n);
    ctx.r3.u64=dst;ctx.r4.u64=src+unsigned(miscompare);
}
REX_EXTERN(__imp__UIScreen__Enter){}
REX_EXTERN(UIManager__GotoScreenImpl){}
REX_EXTERN(__imp__LoadMgr__Poll){
    ++calls;
    if(request)BinStream__ReadEndian(*request,base);
    if(pollInsideSlice){
        PPCContext child{};
        child.lr=syncCaller;child.r3.u64=mgr;
        LoadMgr__PollFrontLoader(child,base);
    }
    seen=limit();
    ctx.r5.u32=123;
    if(overrideLimit)setLimit(3);
    if(fail)throw 1;
}
// The loader's share of a frame, with a made-up clock.
static void paceTest(){
    using T=LoadPace::Clock::time_point;
    using std::chrono::microseconds;
    T now{std::chrono::hours(1)};
    LoadPace p;
    auto step=[&](int us){now+=microseconds(us);return p.smooth(now);};
    assert(p.smooth(now) && p.slice==7);
    // On time: grows a little, never past its limit.
    for(int i=0;i<60;++i)assert(step(16667));
    assert(p.slice==8);
    // A light and a heavy picture in turn still average one refresh each.
    for(int i=0;i<20;++i)assert(step(i&1?10000:23300));
    assert(p.slice==8);
    // A long load ends up with the large slice, a new menu change starts over.
    for(int i=0;i<20;++i)step(16667);
    assert(!step(16667));
    assert(step(400000) && p.slice==7);
    // Late pictures: smaller slices first, then only speed matters.
    unsigned smooth=0;
    while(step(33333)){assert(p.slice>=LoadPace::least);assert(++smooth<20);}
    assert(p.slice==LoadPace::least && smooth>=6);
    assert(!step(16667) && step(400000) && p.slice==7);
    std::puts("PASS loader pace, growth, back-off, long loads and restart");
}
int main(){
    paceTest();
    assert(arena.Reserve() && arena.Commit(ui,64) && arena.Commit(mgr,64));
    put(ui+16,1);
    put(mgr+24,0x44003000);
    PPCContext c{};
    c.lr=caller;
    c.r3.u64=mgr;
    auto check=[&](float expected,float ms=10.f){
        const unsigned before=calls;
        setLimit(ms);
        c.r5.u32=0;
        bool caught=false;
        try{LoadMgr__Poll(c,arena.Base());}catch(int){caught=true;}
        assert(caught==fail && calls==before+1 && seen==expected && c.r5.u32==123);
        assert(limit()==(overrideLimit?3:ms));
    };
    for(auto state:{MenuLoad::none,MenuLoad::calibration,MenuLoad::continueSelected}){
        menuTiming.menu=state;check(10);
    }
    constexpr U screen=0x40008000,name=screen+128;
    assert(arena.Commit(screen,256));
    put(ui+0x30,screen);put(screen+0x18,name);
    auto target=[&](const char* label){
        std::strcpy(reinterpret_cast<char*>(arena.Translate(name,64)),label);
    };
    // SystemPoll can reach a new destination before the next display
    // sample. Eligibility always follows the live UI, even between swaps.
    menuTiming.menu=MenuLoad::none;
    for(auto label:{"main_hub_screen","dx_welcome_screen","song_select_enter_screen","song_select_screen"}){
        target(label);check(7);
        assert(IsLoadingMenu(PendingMenu(arena)) && menuTiming.menu==MenuLoad::none);
    }
    menuTiming.menu=MenuLoad::songs;
    for(auto label:{"song_select_screen_extra","game_screen","first_time_calibration",""}){
        target(label);check(10);
    }
    target("part_difficulty_screen");check(7);
    assert(!IsLoadingMenu(PendingMenu(arena)));
    target("main_hub_screen");
    for(U p:{0u,screen+1,0xfffffff0u}){put(ui+0x30,p);check(10);}
    put(ui+0x30,screen);put(screen+0x18,0xfffffff0u);check(10);
    put(screen+0x18,name);check(7);
    std::puts("PASS first loader poll, stale display state and corrupt destination fallback");
    fastMenus=false;check(10);fastMenus=true;
    put(ui+16,2);check(10);put(ui+16,1);
    c.lr=0x82519654;check(10);c.lr=caller;
    c.r3.u64=mgr+4;check(10);c.r3.u64=mgr;
    for(U p:{0u,3u,mgr+24}){put(mgr+24,p);check(10);}
    put(mgr+24,0x44003000);
    check(0,0);check(6,6);check(30,30);
    static unsigned audio=0;
    mixerPoll=[](){assert(limit()==10);++audio;};
    check(7);assert(audio==2);
    fastMenus=false;check(10);assert(audio==2);fastMenus=true;
    nativeRasterThread=true;check(7);assert(audio==2);nativeRasterThread=false;
    fail=true;check(7);fail=false;
    assert(audio==3 && limit()==10);
    pollInsideSlice=true;check(7);pollInsideSlice=false;
    assert(audio==5 && jobs==1); // only the two boundaries around Poll
    static PPCContext front{};
    mixerPoll=[](){
        assert(front.r3.u64==0x123456789abcdef0ull && front.lr==0x827bf348);
        ++audio;
    };
    auto syncJob=[&](unsigned expected,U lr=syncCaller,U manager=mgr){
        const auto before=audio,started=jobs;
        const unsigned count=nestedJob?2:1;
        front.lr=lr;front.r3.u64=manager;front.r12.u64=0;
        bool caught=false;
        try{LoadMgr__PollFrontLoader(front,arena.Base());}catch(int e){assert(e==2);caught=true;}
        assert(caught==failJob && jobs==started+count && audio==before+expected);
        if(!caught){
            assert(front.r3.u64==0x123456789abcdef0ull && front.lr==0x827bf348);
            assert(front.r12.u64==0x9876543210fedcbaull);
        }
    };
    syncJob(1);syncJob(0,0x827bf74c);syncJob(0,syncCaller+4);syncJob(0,syncCaller,mgr+4);
    fastMenus=false;syncJob(0);fastMenus=true;
    inSong=true;syncJob(0);inSong=false;
    nativeRasterThread=true;syncJob(0);nativeRasterThread=false;
    nestedJob=true;syncJob(1);
    failJob=true;syncJob(0);failJob=false;syncJob(1);
    const auto beforeObjects=audio;
    auto visit=[](unsigned n){while(n--)band3_stage_objects();};
    mixerPoll=[](){++audio;for(int k=0;k<128;++k)band3_stage_objects();};
    visit(128);
    inSong=true;
    fastMenus=false;visit(128);fastMenus=true;
    nativeRasterThread=true;visit(128);nativeRasterThread=false;
    visit(127);assert(audio==beforeObjects);
    visit(1);assert(audio==beforeObjects+1);
    visit(256);assert(audio==beforeObjects+3);
    inSong=false;
    std::puts("PASS bounded song script mixing, mode guards and no recursive mixer entry");
    mixerPoll=nullptr;
    syncJob(0);
    std::puts("PASS synchronous loader post-call audio, exact caller, nested jobs, unwinding and registers");
    overrideLimit=true;check(7);
    overrideLimit=false;setLimit(10);
    // Loading that goes on gets the large slice. The difficulty screen, which
    // has no loading indicator, goes back to the title's own setting.
    const auto end=LoadPace::Clock::now()+std::chrono::milliseconds(1600);
    while(LoadPace::Clock::now()<end){
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        LoadMgr__Poll(c,arena.Base());
    }
    check(24);
    target("part_difficulty_screen");check(10);
    target("main_hub_screen");check(24);
    std::puts("PASS menu slice, one original call, mode, transition, queue, budget and restoration");
    assert(arena.Commit(splash,256));
    put(splash+148,5);put(splash+80,0x40002000);put(splash+92,0x01000000);
    put(splash+12,0);
    c.lr=0x82741948;
    c.r31.u64=splash;
    auto waitCheck=[&](U expected,U ms=16,U event=splash+144){
        const U before=waitCount;
        c.r3.u64=event;c.r4.u64=ms;
        SynchronizationEvent__Wait(c,arena.Base());
        assert(waitCount==before+1 && waitEvent==event && waitMs==expected && c.r3.u64==1);
    };
    waitCheck(80);waitCheck(80,33);waitCheck(0,0);waitCheck(100,100);waitCheck(~0u,~0u);
    progress.begin();
    progress.firstMovie();
    for(int i=0;i<32;++i)waitCheck(80);
    waitCheck(240);waitCheck(240,33);waitCheck(0,0);waitCheck(100,100);
    waitCheck(16,16,splash+140);
    c.lr=0x82741944;waitCheck(16);c.lr=0x82741948;
    fastMenus=false;waitCheck(16);fastMenus=true;
    put(splash+148,7);waitCheck(16);put(splash+148,5);
    put(splash+80,0);waitCheck(16);put(splash+80,0x40002000);
    put(splash+92,0);waitCheck(16);put(splash+92,0x01000000);
    put(splash+12,0x01000000);waitCheck(16);
    put(splash+12,0);
    progress.mark("intro_movie_screen");
    waitCheck(80);
    progress.begin();progress.firstMovie();waitCheck(80);
    std::puts("PASS splash movie pacing, original event, return value, timeout and state guards");
    assert(arena.Commit(stream,4096) && arena.Commit(vt,64));
    put(stream,vt);put(stream+2124,data);
    put(stream+2220,stream+52);put(stream+2224,stream+56);
    put(stream+52,0x01000005);put(stream+2108,64);
    put(vt+16,0x827ca3a8);put(vt+32,0x827ca668);
    put(data+1,0x1234abcd);
    PPCContext job{};
    auto runRead=[&](U n,bool native,U out=dst){
        put(stream+2212,1);put(stream+2228,91);
        put(dst,0x11111111);
        job.r3.u64=stream;job.r4.u64=out;job.r5.u64=n;
        const U before=originalReads;
        request=&job;
        LoadMgr__Poll(c,arena.Base());
        request=nullptr;
        assert(originalReads==before+!native);
        auto get=[](U addr){return MenuWord(arena.Translate(addr,4));};
        if(native || emulateRead){
            assert(get(stream+2212)==1+n && get(stream+2228)==91+n);
            assert(get(dst)==(n==2?0x12341111u:0x1234abcdu));
            assert(job.r3.u64==dst && job.r4.u64==data+1+unsigned(miscompare));
        }else{
            assert(get(stream+2212)==1 && get(stream+2228)==91 && get(dst)==0x11111111);
        }
    };
    overrideLimit=false;menuTiming.menu=MenuLoad::none;
    emulateRead=true;
    for(unsigned i=0;i<64;++i)runRead(4,false);
    emulateRead=false;
    runRead(4,true);runRead(1,false);runRead(8,false);
    runRead(4,false,data+1);runRead(4,false,stream+2228);runRead(4,false,vt+8);
    runRead(4,false,0xfefefefe);
    fastMenus=false;runRead(4,false);fastMenus=true;
    inSong=true;runRead(4,false);inSong=false;
    put(stream+4,0x01000000);runRead(4,false);put(stream+4,0);
    put(stream+8,0x40000100);runRead(4,false);put(stream+8,0);
    put(stream+28,0x01000000);runRead(4,false);put(stream+28,0);
    put(vt+16,0x827ca3a0);runRead(4,false);put(vt+16,0x827ca3a8);
    put(vt+32,0x827ca66c);runRead(4,false);put(vt+32,0x827ca668);
    put(stream+2124,0xfffffffdu);runRead(4,false);put(stream+2124,data);
    put(stream+52,0x01000004);runRead(4,false);put(stream+52,5);
    put(stream+2108,4);runRead(4,false);put(stream+2108,64);
    put(stream+2220,stream+56);runRead(4,false);put(stream+2220,stream+52);
    put(stream+2224,stream+2104);runRead(4,false);put(stream+2224,stream+56);
    runRead(4,true);
    const U outside=originalReads;
    job.r3.u64=stream;job.r4.u64=dst;job.r5.u64=4;
    BinStream__ReadEndian(job,arena.Base());
    assert(originalReads==outside+1);
    emulateRead=true;miscompare=true;
    runRead(2,false);
    emulateRead=miscompare=false;runRead(4,false);
    std::puts("PASS loader-only reads, exact bytes and positions, plain stream guards, alias and mismatch fallback");
}
