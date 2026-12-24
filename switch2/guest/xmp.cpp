// SPDX-License-Identifier: BSD-3-Clause
// Adapted from ReXGlue 0.10.1 xam_msg.cpp, apps/xmp_app.cpp and app_manager.cpp.
// Copyright 2020-2022 Ben Vanik and Xenia contributors. Modified by Tom Clay, 2026.
// See ../vendor/rexglue/LICENSE.
#include "xmp.h"
#include "../image/metadata.h"
#include "../image/xex.h"
#include <rex/ppc/context.h>
#include <rex/system/xtypes.h>
#include <bit>
#include <cstring>
#include <mutex>

namespace band3::nx2 {
namespace {
using rex::X_HRESULT;
using rex::X_RESULT;
constexpr uint32_t xmp_app=0xfa, status=0x70009, set_controller=0x7001a,
                   get_controller=0x7001b, not_implemented=0x80004001;
struct BackgroundMusic {
    guestmem::Arena* arena{};
    bool title_override{};
};
BackgroundMusic music{};
std::mutex gate;

uint32_t read(const uint8_t* p) {
    uint32_t value;
    std::memcpy(&value,p,4);
    return std::byteswap(value);
}
void write(uint8_t* p,uint32_t value) {
    const auto be=std::byteswap(value);
    std::memcpy(p,&be,4);
}
uint8_t* output(uint32_t address) {
    if(!address || address%4)return nullptr;
    const auto at=guestmem::Offset(address);
    constexpr auto end=image::kImageBase+image::kImageSize+
                       (image::kCodeSize+65536ull)/4*sizeof(PPCFunc*);
    if((at>=image::kGuestHeader && at<image::kModuleVariable+guestmem::Arena::kPage) ||
       (at>=image::kImageBase && at<image::kImageBase+0xc60000) ||
       (at>=image::kImageBase+0xe60000 && at<end))return nullptr;
    return music.arena->Translate(address,4);
}
uint8_t* last_error(uint32_t pcr) {
    // XGetOverlappedExtendedError(0) reads KPCR.CurrentThread->LastError.
    if(!pcr || pcr%4)return nullptr;
    const auto* p=music.arena->Translate(pcr,0x104);
    if(!p)return nullptr;
    const auto self=read(p+0x100);
    if(!self || self%4 || !music.arena->Translate(self,0x164))return nullptr;
    return output(self+0x160);
}

uint32_t dispatch(uint32_t app,uint32_t message,uint32_t buffer,uint32_t length) {
    if(app!=xmp_app)return X_E_NOTFOUND;
    if(message!=status && message!=get_controller && message!=set_controller)
        return X_E_FAIL; // no system music player, playlists or capture
    const uint32_t bytes=message==status?8:12;
    if(!buffer || buffer%4 || (length && length!=bytes))return X_E_INVALIDARG;
    const auto* args=music.arena->Translate(buffer,bytes);
    if(!args)return X_E_INVALIDARG;
    const auto client=read(args);
    if(client!=2)return client==0?not_implemented:X_E_INVALIDARG;
    const auto second=read(args+4);
    if(message==status){
        auto* state=output(second);
        if(!state)return X_E_INVALIDARG;
        write(state,0); // XmpApp::State::kIdle
        return X_E_SUCCESS;
    }
    const auto third=read(args+8);
    if(message==set_controller){
        // The title takes the override with (2,0,1). Its two restore paths
        // send (2,0,0) or (2,4,0). With no external player both release the
        // local lock. Neither starts or stops the game's own audio stream.
        if(third>1 || (second!=0 && !(second==4 && third==0)))return X_E_INVALIDARG;
        music.title_override=third!=0;
        return X_E_SUCCESS;
    }
    auto* controller=output(second);
    auto* locked=output(third);
    if(!controller || !locked || controller==locked)return X_E_INVALIDARG;
    // The local title is the sole controller. Report an exclusive lock
    // only while it has explicitly overridden background music.
    write(controller,0);
    write(locked,music.title_override?1:0);
    return X_E_SUCCESS;
}

uint32_t request(PPCContext& ctx,uint8_t* base,bool extended) {
    std::lock_guard lock(gate);
    if(!music.arena || !base || music.arena->Base()!=base)return X_E_INVALIDARG;
    // No event/APC completion is available here. Never claim pending I/O.
    if(ctx.r5.u32)return not_implemented;
    if(extended && ctx.r8.u32 &&
       (ctx.r8.u32%4 || !music.arena->Translate(ctx.r8.u32,8)))return X_E_INVALIDARG;
    auto* error=last_error(ctx.r13.u32);
    if(!error)return X_E_INVALIDARG;
    const auto result=dispatch(ctx.r3.u32,ctx.r4.u32,ctx.r6.u32,ctx.r7.u32);
    if(result==X_E_NOTFOUND){
        write(error,X_ERROR_NOT_FOUND);
        return X_E_INVALIDARG;
    }
    if(result==X_E_SUCCESS)write(error,X_ERROR_SUCCESS);
    return result;
}
} // namespace

bool BindXmp(guestmem::Arena& arena) {
    std::lock_guard lock(gate);
    if(!arena.Base() || music.arena)return false;
    music={&arena,false};
    return true;
}
void UnbindXmp() {
    std::lock_guard lock(gate);
    music={};
}
extern "C" REX_FUNC(__imp__XMsgInProcessCall) {
    std::lock_guard lock(gate);
    if(!music.arena || !base || music.arena->Base()!=base){
        ctx.r3.u64=X_E_INVALIDARG;
        return;
    }
    ctx.r3.u64=dispatch(ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,ctx.r6.u32);
}
extern "C" REX_FUNC(__imp__XMsgStartIORequest) {
    ctx.r3.u64=request(ctx,base,false);
}
extern "C" REX_FUNC(__imp__XMsgStartIORequestEx) {
    ctx.r3.u64=request(ctx,base,true);
}
} // namespace band3::nx2
