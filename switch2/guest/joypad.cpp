// SPDX-License-Identifier: GPL-2.0-only
// The title normally creates an Xbox worker solely to update its four input
// slots. NX2 runs one complete pass on startup and before the game's polls.
// Only this title-specific worker is adapted. Other thread requests still
// go to ExCreateThread, where unsupported scheduling is reported.
#include <rex/ppc/context.h>
#include <chrono>
#include <stdexcept>
#include "../startup_log.h"
#include "workers.h"
#include "menu_backdrop.h"
#include "../guestmem/exports.h"
REX_EXTERN(anon__InitXinputJoypadThreadData);
REX_EXTERN(anon__RunXinputJoypadLoop);
REX_EXTERN(__imp__JoypadPollCommon);
REX_EXTERN(__imp__JoypadPollForButton);
REX_EXTERN(__imp__rb3_ReadSingleXinputJoypad);
REX_EXTERN(__imp__Game__UpdatePausedState);
extern "C" void band3_refresh_input();
namespace {
using Clock=std::chrono::steady_clock;
bool polling=false,busy=false;
thread_local unsigned commonDepth=0;
Clock::time_point next{};
void poll(PPCContext& caller,uint8_t* base){
    if(!polling || busy || Clock::now()<next)return;
    struct Scope{
        Scope(){busy=true;}
        ~Scope(){busy=false;}
    } scope;
    band3::nx2::PumpWorkers();
    band3_refresh_input();
    // Retain this thread's guest stack and PCR but isolate volatile registers.
    PPCContext worker=caller;
    worker.r1.u64-=256;
    if(worker.r1.u32<0x71004000 || worker.r1.u32>=0x71040000)
        throw std::runtime_error("Input stack unavailable");
    anon__RunXinputJoypadLoop(worker,base);
    next=Clock::now()+std::chrono::milliseconds(4);
}
}
extern "C" void band3_stop_polling(){
    polling=false;busy=false;next={};
    band3::nx2::ResetSongInput();
}
REX_EXTERN(Game__UpdatePausedState){
    // Same TU5 flag as upstream song_pause.cpp. Keep all menu navigation
    // separate even while the paused track remains visible behind it.
    const auto game=ctx.r3.u32;
    __imp__Game__UpdatePausedState(ctx,base);
    const auto* p=game?band3::nx2::guestmem::ServiceBytes(base,game,0x79):nullptr;
    band3::nx2::songPaused=!p || p[0x78]!=0;
}
REX_EXTERN(XinputJoypadThreadStart){
    PPCContext worker=ctx;
    anon__InitXinputJoypadThreadData(worker,base);
    polling=true;next={};
    poll(ctx,base);
    band3::nx2::startupLog.note("Controller service completed its first four-player poll");
}
REX_EXTERN(XinputJoypadThreadDestruction){band3_stop_polling();}
REX_EXTERN(JoypadPollCommon){
    poll(ctx,base);
    // One pass consumes the four players in sequence. Refreshing all four
    // again on a slow later player can discard an earlier player's release
    // before its next read. A modal poll can still start its own pass.
    struct Scope{
        Scope(){++commonDepth;}
        ~Scope(){--commonDepth;}
    } scope;
    __imp__JoypadPollCommon(ctx,base);
}
REX_EXTERN(JoypadPollForButton){poll(ctx,base);__imp__JoypadPollForButton(ctx,base);}
REX_EXTERN(rb3_ReadSingleXinputJoypad){
    if(!commonDepth)poll(ctx,base);
    __imp__rb3_ReadSingleXinputJoypad(ctx,base);
}
