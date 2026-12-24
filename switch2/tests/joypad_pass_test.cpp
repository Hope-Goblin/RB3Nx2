// SPDX-License-Identifier: GPL-2.0-only
#include <cassert>
#include <cstdio>
#include "../guest/joypad.cpp"
#include "../pad_history.h"
using namespace band3::input::xbox;
using band3::nx2::PadHistory;
static PadHistory p;
static uint16_t current,previousEdge,pendingEdge,titleState;
static int calls,presses,releases;
static bool interrupt;
static uint64_t t;
namespace band3::nx2 { void PumpWorkers(){} }
namespace band3::nx2::guestmem {
uint8_t* ServiceBytes(uint8_t* base,uint32_t address,size_t n){
    return address==8 && n<=248 ? base+8 : nullptr;
}
}
REX_EXTERN(__imp__Game__UpdatePausedState){ctx.r3.u64=0;}
extern "C" void band3_refresh_input(){
    ++calls;
    current=p.poll(t,band3::nx2::StageChords(),band3::nx2::tapStrum);
}
REX_EXTERN(anon__InitXinputJoypadThreadData){}
REX_EXTERN(anon__RunXinputJoypadLoop){
    pendingEdge|=current & ~previousEdge;
}
REX_EXTERN(__imp__rb3_ReadSingleXinputJoypad){
    if(ctx.r4.u32!=0)return;
    const auto nextState=current|pendingEdge;
    previousEdge=pendingEdge;
    pendingEdge=0;
    if((titleState^nextState)&kDpadDown) {
        if(nextState&kDpadDown)++presses;
        else ++releases;
    }
    titleState=nextState;
}
REX_EXTERN(__imp__JoypadPollCommon){
    for(int i=0;i<4;++i){
        ctx.r4.u32=i;
        if(i==1){
            t+=30; next={};  // model a 30ms dispatch for player one's message
            if(interrupt)throw 1;
        }
        rb3_ReadSingleXinputJoypad(ctx,base);
    }
}
REX_EXTERN(__imp__JoypadPollForButton){JoypadPollCommon(ctx,base);}
int main(){
    PPCContext ctx{}; uint8_t fake[256]{};
    using namespace band3::nx2;
    ResetSongInput();
    assert(!StageChords());
    fastMenus=false;EnterBackdrop("game_screen");
    assert(activeBackdrop==Backdrop::off && StageChords());
    EnterBackdrop("lose_screen");assert(!StageChords());
    fastMenus=true;EnterBackdrop("game_screen");
    ctx.r3.u64=8;Game__UpdatePausedState(ctx,fake);assert(StageChords());
    EnterBackdrop("song_select_screen");assert(!StageChords());
    EnterBackdrop("game_screen");fake[8+0x78]=1;
    ctx.r3.u64=8;Game__UpdatePausedState(ctx,fake);assert(!StageChords());
    fake[8+0x78]=0;
    ctx.r3.u64=16;Game__UpdatePausedState(ctx,fake);assert(!StageChords());
    ctx.r3.u64=8;Game__UpdatePausedState(ctx,fake);assert(StageChords());
    ctx.r1.u64=0x71029000;
    p.connect(0);
    XinputJoypadThreadStart(ctx,fake);
    assert(calls==1);
    p.observe(4,kDpadDown); p.observe(8,0); p.observe(12,kDpadDown); p.observe(16,0);
    for(unsigned i=1;i<=4;++i) {
        t=i*66; next={}; JoypadPollCommon(ctx,fake);
    }
    std::printf("4 passes, refreshes=%d down=%d up=%d\n",calls-1,presses,releases);std::fflush(stdout);
    assert(calls==5&&presses==2&&releases==2);
    interrupt=true;
    try{next={};JoypadPollCommon(ctx,fake);assert(false);}catch(int){}
    assert(calls==6);
    interrupt=false;next={};rb3_ReadSingleXinputJoypad(ctx,fake);assert(calls==7);
    next={};JoypadPollForButton(ctx,fake);assert(calls==8);
    // The same samples should reach the pause menu one at a time and the
    // resumed song together. Keep the history continuous across both.
    auto queueChord=[]{
        p.observe(t+4,kButtonA);
        p.observe(t+8,kButtonA|kDpadUp);
        p.observe(t+12,0);
    };
    auto pass=[&]{
        t+=66;next={};JoypadPollCommon(ctx,fake);
        return titleState;
    };
    fake[8+0x78]=1;ctx.r3.u64=8;Game__UpdatePausedState(ctx,fake);
    queueChord();
    assert(pass()==kButtonA);
    assert(pass()==(kButtonA|kDpadUp));
    assert(pass()==0);
    fake[8+0x78]=0;ctx.r3.u64=8;Game__UpdatePausedState(ctx,fake);
    queueChord();
    assert(pass()==(kButtonA|kDpadUp));
    assert(pass()==0);
    assert(calls==13);
    band3_stop_polling();next={};JoypadPollCommon(ctx,fake);assert(calls==13 && !StageChords());
}
