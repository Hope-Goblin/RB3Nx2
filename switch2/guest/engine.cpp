// SPDX-License-Identifier: GPL-2.0-only
// Local-build bridge. Only the private link provides the generated symbols.
#include "guest_entry.h"
#include "guest_fingerprint.h"
#include <rex/ppc/context.h>
#include <bit>
#include <array>
#include <cstdint>
#include <cstring>
#include <cfenv>
#include <stdexcept>

REX_EXTERN(GameGem__GetHighestSlot);
REX_EXTERN(SimpleTempoMap__TickToTime);
REX_EXTERN(SimpleTempoMap__TimeToTick);

namespace band3::nx2 {
std::string BootImage(const std::filesystem::path&);
namespace {
int highest(unsigned buttons){
    alignas(64) std::array<uint8_t,128> bytes{};
    PPCContext ctx{};
    ctx.fpscr.loadFromHost();
    ctx.r3.u64=buttons & 31u;
    GameGem__GetHighestSlot(ctx,bytes.data());
    return ctx.r3.s32;
}
double convert(double value,double bpm,PPCFunc* call){
    // Only these two fixed-tempo leaf routines use this private 128-byte
    // scratch window. Their object contains ms per tick at offset four.
    if(!(bpm>0. && bpm<=1000.))throw std::invalid_argument("Bad tempo");
    alignas(64) std::array<uint8_t,128> bytes{};
    PPCContext ctx{};
    ctx.r3.u64=64;
    ctx.f1.f64=value;
    const auto scale=std::byteswap(std::bit_cast<uint32_t>(float(60000./(480.*bpm))));
    std::memcpy(bytes.data()+68,&scale,4);
    std::fenv_t env{};
    const bool saved=std::fegetenv(&env)==0;
    ctx.fpscr.InitHost();
    call(ctx,bytes.data());
    if(saved)std::fesetenv(&env);
    return ctx.f1.f64;
}
double timeFor(double tick,double bpm){return convert(tick,bpm,SimpleTempoMap__TickToTime);}
double tickFor(double ms,double bpm){return convert(ms,bpm,SimpleTempoMap__TimeToTick);}
const GuestApi implementation{BootImage,highest,timeFor,tickFor,layout::fileSize,layout::fingerprint};
}
// Explicit anchor for the private link. The ordinary host has no module.
extern "C" void band3_install_module(){module=&implementation;}
} // namespace band3::nx2
