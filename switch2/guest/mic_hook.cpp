// SPDX-License-Identifier: GPL-2.0-only
// The game runs one thread for each of its four USB microphone slots. They
// read an accessory library which has nothing behind it here. The first one
// hands the game the console's microphone instead, in the way of slopband3's
// src/Hooks/usb_mic.cpp. The others only wait for the end.
#include "../guestmem/exports.h"
#include "../microphone.h"
#include "../startup_log.h"
#include "src/Audio/usb_mic.h"
#include <rex/ppc/context.h>
#include <array>
#include <cstring>

REX_EXTERN(__imp__MicXbox__Poll);
REX_EXTERN(ExternalMicClientMgr__GetMasterForIndex);
REX_EXTERN(ExternalMicClientProxy__OnMicConnected);
REX_EXTERN(ExternalMicClientMgr__AddAudio);
REX_EXTERN(ExternalMicClientMgr__OnMicDisconnected);
REX_EXTERN(ExternalMicClientMgr__GetRequiredGain);
REX_EXTERN(Symbol__Symbol);
REX_EXTERN(rb3_Sleep);

namespace band3::nx2 {
namespace {
using namespace audio::usb_mic;
using guestmem::ServiceBytes;
using U=uint32_t;
using B=uint8_t;
// ExternalMic: its slot, the destructor's request to end, and what the game
// counts as connected.
constexpr U kSlot=4,kQuit=8,kConnected=9;
// Below this thread's frame, with the callees' frames below that.
constexpr U kPcm=0x1000+U(kMaxChunk),kName=0x100,kCalls=0x2000;
constexpr U kMute=0x9068; // MicXbox
bool singing=false;

U be(const B* p){U v;std::memcpy(&v,p,4);return std::byteswap(v);}
PPCContext callFrom(const PPCContext& ctx){
    PPCContext call{};
    call.r1.u64=ctx.r1.u32-kCalls;
    call.r13=ctx.r13;
    return call;
}
void sleep(const PPCContext& ctx,B* base,unsigned ms){
    auto call=callFrom(ctx);
    call.r3.u64=ms;
    rb3_Sleep(call,base);
}
// Refused until the game has made its own object for the slot.
bool connect(const PPCContext& ctx,B* base,U slot){
    auto call=callFrom(ctx);
    call.r3.u64=slot;
    ExternalMicClientMgr__GetMasterForIndex(call,base);
    const U proxy=call.r3.u32;
    const U at=ctx.r1.u32-kName;
    auto* text=ServiceBytes(base,at,32);
    if(!proxy || !text)return false;
    std::memset(text,0,32);
    std::memcpy(text+16,"generic_usb",12);
    call=callFrom(ctx);
    call.r3.u64=at;call.r4.u64=at+16;
    Symbol__Symbol(call,base);
    call=callFrom(ctx);
    call.r3.u64=proxy;call.r4.u64=slot;call.r5.u64=0;call.r6.u64=at;
    ExternalMicClientProxy__OnMicConnected(call,base);
    return !call.r3.u32;
}
void disconnect(const PPCContext& ctx,B* base,U slot){
    auto call=callFrom(ctx);
    call.r3.u64=slot;
    ExternalMicClientMgr__OnMicDisconnected(call,base);
}
void feed(const PPCContext& ctx,B* base,U slot){
    auto call=callFrom(ctx);
    call.r3.u64=slot;
    ExternalMicClientMgr__GetRequiredGain(call,base);
    const float ratio=GainRatio(float(call.f1.f64));
    const U at=ctx.r1.u32-kPcm;
    for(;;){
        std::array<B,kMaxChunk> pcm;
        const auto n=ReadMicrophone(pcm);
        auto* out=n?ServiceBytes(base,at,U(n)):nullptr;
        if(!out)return;
        ApplyGain(std::span(pcm).first(n),ratio);
        std::memcpy(out,pcm.data(),n);
        call=callFrom(ctx);
        call.r3.u64=slot;call.r4.u64=at;call.r5.u64=n;
        ExternalMicClientMgr__AddAudio(call,base);
        if(n<pcm.size())return;
    }
}
}
extern "C" REX_FUNC(ExternalMicThreadEntry){
    const U mic=ctx.r3.u32;
    auto* self=ServiceBytes(base,mic,16);
    if(!self){ctx.r3.u64=0;return;}
    const U slot=be(self+kSlot);
    Slot state;
    while(!self[kQuit]){
        const auto now=Clock::now();
        switch(slot?Action::kWait:state.Next(MicrophoneReady(),now)){
        case Action::kConnect:{
            const bool accepted=connect(ctx,base,slot);
            state.Connected(accepted,now);
            if(accepted){
                self[kConnected]=1;singing=true;
                startupLog.later("Microphone: connected to the game");
            }
            break;
        }
        case Action::kFeed:feed(ctx,base,slot);break;
        case Action::kDisconnect:
            disconnect(ctx,base,slot);
            self[kConnected]=0;singing=false;
            state.Disconnected();
            startupLog.later("Microphone: disconnected from the game");
            break;
        case Action::kWait:break;
        }
        // The game reads once per frame. An unused slot costs next to nothing.
        sleep(ctx,base,state.connected()?8:200);
    }
    if(state.connected()){disconnect(ctx,base,slot);self[kConnected]=0;singing=false;}
    ctx.r3.u64=0;
}
// The game would play the singer back. Through the console's own speakers that
// goes straight into its microphone again and starts to howl.
extern "C" REX_FUNC(MicXbox__Poll){
    const U mic=ctx.r3.u32;
    auto* mute=singing?ServiceBytes(base,mic+kMute,1):nullptr;
    if(!mute){__imp__MicXbox__Poll(ctx,base);return;}
    const B before=*mute;
    *mute=1;
    __imp__MicXbox__Poll(ctx,base);
    *mute=before;
}
}
