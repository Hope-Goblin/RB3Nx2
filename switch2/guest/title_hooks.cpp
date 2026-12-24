// SPDX-License-Identifier: GPL-2.0-only
// Local title hooks adapted from slopband3 src/patches.cpp and milo_scene.cpp.
#include <rex/ppc/context.h>
#include "../startup_log.h"
#include "../guestmem/exports.h"
#ifdef __SWITCH2__
#include <switch.h>
#else
#include <random>
#endif
#include "src/Input/instruments.h"

void UpdateArkHook(PPCRegister& drive){
    // The pinned TU5 image contains the string "d:" at this address.
    // files.cpp resolves the disc alias inside the read-only title mount.
    drive.u64=0x82089b50u;
}
void ControllerHook(PPCRegister& subtype){
    // The input driver already encoded the selected device. Deluxe needs
    // the real gamepad identity here to select its own controller mapping.
    const auto type=uint8_t(subtype.u64);
    if(type!=band3::input::kSubtypeGamepad && !band3::input::IsRb3InstrumentSubtype(type))
        subtype.u64=band3::input::kSubtypeGuitarAlternate;
}
void SongCountHook(PPCRegister& limit){
    limit.u64=32000; // slopband3 Deluxe startup default
}

// Use the standard one-player-per-instrument rules. These are the
// upstream paths with duplicate parts and head-to-head both disabled.
// Preserve the incoming join flags, original part test and watcher setup.
void DuplicatePartsJoinHook(PPCRegister&){}
bool DuplicatePartsPartTakenHook(PPCRegister&,PPCRegister&,PPCRegister&){return false;}
void DuplicatePartsChooseDiffHook(PPCRegister&,PPCRegister&,PPCRegister&,PPCRegister&){}
void DuplicatePartsNewWatcherHook(PPCRegister&,PPCRegister&,PPCRegister&,
                                   PPCRegister&,PPCRegister&,PPCRegister&){}

// GoCentral is off. Preserve the platform login flag loaded by
// RockCentralGateway::Poll and let the original branch handle offline mode.
void GoCentralRockCentralLogin(PPCRegister&){}

// No network provider in the Switch 2 build. Report WSASYSNOTREADY to
// both startup APIs. Leave caller buffers untouched on failure.
REX_EXTERN(__imp__NetDll_XNetStartup){
    band3::nx2::startupLog.note("Title requested networking. Network unavailable, running offline");
    ctx.r3.u64=10091;
}
// HxGuid::Generate requests 16 local random bytes even without a link.
REX_EXTERN(__imp__NetDll_XNetRandom){
    const auto n=ctx.r5.u32;
    if(!n){ctx.r3.u64=0;return;}
    auto* out=n<=65536?band3::nx2::guestmem::ServiceBytes(base,ctx.r4.u32,n):nullptr;
    if(!out){ctx.r3.u64=10014;return;}
#ifdef __SWITCH2__
    randomGet(out,n);
#else
    std::random_device source;
    for(unsigned i=0;i<n;++i)out[i]=uint8_t(source());
#endif
    ctx.r3.u64=0;
}
REX_EXTERN(__imp__NetDll_WSAStartup){ctx.r3.u64=10091;}
REX_EXTERN(__imp__NetDll_XNetGetEthernetLinkStatus){ctx.r3.u64=0;}
REX_EXTERN(__imp__NetDll_XNetCleanup){ctx.r3.u64=10093;}

// The private SD layout supplies the original archives. On desktop these
// hooks return true only if an external scene object was opened and read.
// Returning false delegates both operations to the actual Milo loader.
namespace { unsigned preloads{},postloads{}; }
extern "C" void band3_finish_scenes(){
    if(preloads || postloads)
        band3::nx2::startupLog.note("Milo archive calls, preload "+std::to_string(preloads)+
            ", postload "+std::to_string(postloads));
    preloads=postloads=0;
}
bool MiloScenePreLoadHook(PPCRegister&,PPCRegister&,PPCRegister&,PPCRegister&){
    if(!preloads++)band3::nx2::startupLog.note("Milo began loading archived scene objects");
    return false;
}
bool MiloScenePostLoadHook(PPCRegister&,PPCRegister&,PPCRegister&,PPCRegister&){
    if(!postloads++)band3::nx2::startupLog.note("Milo reached archive scene postload");
    return false;
}
