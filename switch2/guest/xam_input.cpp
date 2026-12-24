// SPDX-License-Identifier: GPL-2.0-only
// XAM calling conventions follow ReXGlue v0.10.1 src/kernel/xam/xam_input.cpp.
// Xenia and ReXGlue notices are in ../vendor/rexglue/LICENSE.
#include "xam_input.h"
#include "../startup_log.h"
#include "src/Input/input_system.h"
#include <rex/ppc/context.h>
#include <rex/input/input.h>
#include <rex/system/xtypes.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#if defined(BAND3_NX2_FULL_HOST) || (defined(__SWITCH2__) && defined(__aarch64__))
#include "../guestmem/exports.h"
#elif defined(__SWITCH2__)
#include "../guestmem/fold.h"
#endif
#if defined(__SWITCH2__) && defined(__aarch64__)
#include <switch.h>
#endif

#if defined(BAND3_NX2_XAM_TEST_CLOCK)
extern "C" uint64_t band3_input_test_millis();
#endif

namespace {
using rex::X_RESULT;
using namespace rex::input;
using Op = Band3InputOp;
constexpr uint32_t unsupported=50; // ERROR_NOT_SUPPORTED
std::atomic<bool> idle_enabled{true};
std::atomic<uint64_t> last_activity_ns{};
// Capture only reports actually delivered to the title. Each checkpoint
// gives the latest state plus the last 12 button changes in poll order.
// This keeps short taps visible even if both edges fall between SD writes.
struct InputTrace {
    struct Edge {unsigned report;uint16_t buttons;uint8_t triggers;};
    static constexpr unsigned capacity=12;
    std::array<Edge,capacity> recent{};
    unsigned reports=0,changes=0;
    uint16_t prior=0;
    uint8_t previousTriggers=0;
    uint64_t lastWrite=0;
    void observe(const uint8_t* state, bool raw){
        if(band3::nx2::startupLog.path.empty())return;
#if defined(BAND3_NX2_XAM_TEST_CLOCK)
        const uint64_t now=band3_input_test_millis();
#else
        using namespace std::chrono;
        const uint64_t now=duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
#endif
        ++reports;
        const uint16_t buttons=uint16_t(state[4])<<8|state[5];
        const uint8_t triggers=uint8_t((state[6]>=128?1:0)|(state[7]>=128?2:0));
        if(reports!=1 && (buttons!=prior || triggers!=previousTriggers)){
            recent[changes%capacity]={reports,buttons,triggers};
            ++changes;
        }
        prior=buttons;
        previousTriggers=triggers;
        // The heartbeat distinguishes an idle controller from a stopped
        // guest poller. Never flush on every change or stop after startup.
        if(reports!=1 && now-lastWrite<(changes?2000u:15000u))return;
        lastWrite=now;
        char line[448]{};
        int used=std::snprintf(line,sizeof line,
            "P1 guest %s report %u, packet %02x%02x%02x%02x, buttons %04x, changes %u",
            raw?"raw":"state",reports,unsigned(state[0]),unsigned(state[1]),unsigned(state[2]),
            unsigned(state[3]),unsigned(buttons),changes);
        for(unsigned i=changes>capacity?changes-capacity:0;i<changes && used>=0 && size_t(used)<sizeof line;++i){
            const auto& edge=recent[i%capacity];
            const int n=std::snprintf(line+used,sizeof line-size_t(used)," %u=%04x%s%s",
                edge.report,unsigned(edge.buttons),edge.triggers&1?"+LT":"",edge.triggers&2?"+RT":"");
            if(n<0)break;
            used+=n;
        }
        changes=0;
        band3::nx2::startupLog.note(line);
    }
} inputTrace;
// Independent input readers can overlap. Skip a trace sample on contention
// instead of blocking delivery of a controller report behind another writer.
std::atomic_flag tracing=ATOMIC_FLAG_INIT;
void traceReport(const uint8_t* state,bool raw){
    if(tracing.test_and_set(std::memory_order_acquire))return;
    struct Release {~Release(){tracing.clear(std::memory_order_release);}} release;
    inputTrace.observe(state,raw);
}

// Keep the guest's inactivity policy local to its session. A foreground
// title that suspends its idle timer can report activity while polling.
// Never change system sleep settings or acquire a persistent sleep lock.
bool reportActivity(bool force) {
#if defined(__SWITCH2__) && defined(__aarch64__)
    const auto now=armTicksToNs(armGetSystemTick());
    auto prior=last_activity_ns.load(std::memory_order_relaxed);
    if(!force && now-prior<15'000'000'000ull)return true;
    if(appletGetFocusState()==AppletFocusState_Background)return false;
    if(!last_activity_ns.compare_exchange_strong(prior,now,std::memory_order_relaxed))return true;
    if(R_FAILED(appletReportUserIsActive())){
        last_activity_ns.store(0,std::memory_order_relaxed);
        return false;
    }
#else
    (void)force; // Headless tests have no application idle policy.
#endif
    return true;
}

// The Switch 2 arena folds physical aliases and rejects spans crossing
// mappings. Host fixtures use a small flat view. Only GetState accepts a
// null address, to query connectivity without copying a report.
uint8_t* guestAddress(uint8_t* base, uint32_t offset, size_t length) {
    if (!offset || !base) return nullptr;
#if defined(BAND3_NX2_FULL_HOST) || (defined(__SWITCH2__) && defined(__aarch64__))
    return band3::nx2::guestmem::ServiceBytes(base,offset,length);
#elif defined(__SWITCH2__)
    if (!band3::nx2::guestmem::ValidRange(offset, length)) return nullptr;
    return base + band3::nx2::guestmem::Offset(offset);
#else
    if (uint64_t(offset) + length > (1ull << 32)) return nullptr;
    return base + offset;
#endif
}
uint32_t resolvePlayer(Op operation,uint32_t user,uint32_t flags) {
    if (operation != Op::Vibration && (flags & 0xff) && !(flags & X_INPUT_FLAG_GAMEPAD))
        return 4;
    if ((user & 0xff) == 0xff || (operation != Op::Vibration && (flags & X_INPUT_FLAG_ANY_USER)))
        return 0;
    return user;
}
template <typename Wire>
uint32_t call(Op operation, uint32_t user, uint32_t flags, uint32_t offset, uint8_t* base) {
    auto* bytes = guestAddress(base, offset, sizeof(Wire));
    if (!bytes && (offset || operation != Op::State)) return X_ERROR_BAD_ARGUMENTS;
    user=resolvePlayer(operation,user,flags);
    if (user >= 4) return X_ERROR_DEVICE_NOT_CONNECTED;
    if(operation==Op::State && !idle_enabled.load(std::memory_order_relaxed))reportActivity(false);
    auto result=band3_nx2_xam_input(operation,user,flags,bytes,bytes ? sizeof(Wire) : 0);
    if(!result && bytes && !user && operation==Op::State)traceReport(bytes,false);
    return result;
}

// XInput2 uses up to 32 bytes of raw data, a byte count at +32 and the
// big-endian packet counter at +36. The device report itself follows the
// controller's little-endian byte order. The title strips the two-byte
// wired header and an additional four bytes on wireless instruments.
uint32_t rawState(PPCContext& ctx,uint8_t* base) {
    const auto flags=ctx.r4.u32;
    const auto user=resolvePlayer(Op::State,ctx.r3.u32,flags);
    if(user>=4)return X_ERROR_DEVICE_NOT_CONNECTED;
    if(ctx.r5.u32>1)return X_ERROR_INVALID_PARAMETER;
    const bool output=ctx.r5.u32==1;
    auto* wire=guestAddress(base,ctx.r6.u32,output?33:40);
    if(!wire)return X_ERROR_BAD_ARGUMENTS;
    X_INPUT_CAPABILITIES caps{};
    auto status=band3_nx2_xam_input(Op::Caps,user,flags,reinterpret_cast<uint8_t*>(&caps),sizeof caps);
    if(status)return status;
    if(output)return wire[32]>32?X_ERROR_BAD_ARGUMENTS:unsupported;
    if(caps.type!=XINPUT_DEVTYPE_GAMEPAD)return unsupported;
    const bool wireless=(uint16_t(caps.flags)&X_INPUT_CAPS_WIRELESS)!=0;
    const uint8_t prefix=wireless?4:0;
    constexpr uint8_t reportSize=20;
    if(wire[32]<prefix+reportSize)return X_ERROR_INSUFFICIENT_BUFFER;
    X_INPUT_STATE state{};
    status=band3_nx2_xam_input(Op::State,user,flags,reinterpret_cast<uint8_t*>(&state),sizeof state);
    if(status)return status;
    std::array<uint8_t,24> report{};
    if(wireless){report[1]=1; report[3]=0xf0;}
    auto* data=report.data()+prefix;
    data[1]=reportSize;
    const auto& g=state.gamepad;
    auto little=[&](unsigned offset,uint16_t value){
        data[offset]=uint8_t(value);data[offset+1]=uint8_t(value>>8);
    };
    little(2,g.buttons);
    data[4]=g.left_trigger;data[5]=g.right_trigger;
    little(6,g.thumb_lx);little(8,g.thumb_ly);
    little(10,g.thumb_rx);little(12,g.thumb_ry);
    std::memcpy(wire,report.data(),prefix+reportSize);
    wire[32]=prefix+reportSize;
    std::memcpy(wire+36,&state.packet_number,4);
    if(!user)traceReport(reinterpret_cast<const uint8_t*>(&state),true);
    return X_ERROR_SUCCESS;
}
}

extern "C" void band3_reset_xam_activity() {
    inputTrace={};
    idle_enabled.store(true,std::memory_order_relaxed);
    last_activity_ns.store(0,std::memory_order_relaxed);
}
extern "C" REX_FUNC(__imp__XamResetInactivity) {
    reportActivity(true);
}
extern "C" REX_FUNC(__imp__XamEnableInactivityProcessing) {
    // The caller expects an HRESULT and uses the title scope (zero).
    if(ctx.r3.u32 || ctx.r4.u32>1){ctx.r3.u64=0x80070057u;return;}
    const bool enable=ctx.r4.u32!=0;
    if(!enable && !reportActivity(false)){ctx.r3.u64=0x80004005u;return;}
    idle_enabled.store(enable,std::memory_order_relaxed);
    ctx.r3.u64=0;
}
extern "C" REX_FUNC(__imp__XamInputSendStayAliveRequest) {
    // JoypadPollCommon supplies a bit mask, not a player number. The
    // native pad backend owns wireless links. Refresh only connected slots.
    const auto mask=ctx.r3.u32;
    if(!mask || (mask&~15u)){ctx.r3.u64=X_ERROR_INVALID_PARAMETER;return;}
    bool present=false;
    for(uint32_t slot=0;slot<4;++slot)if(mask&(1u<<slot))
        present|=band3_nx2_xam_input(Op::State,slot,0,nullptr,0)==X_ERROR_SUCCESS;
    if(present && !idle_enabled.load(std::memory_order_relaxed))reportActivity(false);
    ctx.r3.u64=present?X_ERROR_SUCCESS:X_ERROR_DEVICE_NOT_CONNECTED;
}
extern "C" REX_FUNC(__imp__XamInputRawState) {
    ctx.r3.u64=rawState(ctx,base);
}
extern "C" REX_FUNC(__imp__XamInputControl) {
    // No vendor-specific control channel or completion callbacks on NX2.
    // Report synchronous failure so the guest never awaits a nonexistent I/O.
    if(!guestAddress(base,ctx.r5.u32,28)){ctx.r3.u64=X_ERROR_BAD_ARGUMENTS;return;}
    auto status=call<X_INPUT_STATE>(Op::State,ctx.r3.u32,ctx.r4.u32,0,base);
    ctx.r3.u64=status?status:unsupported;
}
extern "C" REX_FUNC(__imp__XamInputGetState) {
    ctx.r3.u64 = call<X_INPUT_STATE>(Op::State,ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,base);
}
extern "C" REX_FUNC(__imp__XamInputGetCapabilities) {
    ctx.r3.u64 = call<X_INPUT_CAPABILITIES>(Op::Caps,ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,base);
}
extern "C" REX_FUNC(__imp__XamInputGetCapabilitiesEx) {
    ctx.r3.u64 = call<X_INPUT_CAPABILITIES>(Op::Caps,ctx.r4.u32,ctx.r5.u32,ctx.r6.u32,base);
}
extern "C" REX_FUNC(__imp__XamInputSetState) {
    ctx.r3.u64 = call<X_INPUT_VIBRATION>(Op::Vibration,ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,base);
}
extern "C" REX_FUNC(__imp__XamInputGetKeystroke) {
    ctx.r3.u64 = call<X_INPUT_KEYSTROKE>(Op::Keystroke,ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,base);
}

// Swap to User passes four big-endian source slot numbers. Slopband3's
// RemapPlayers checks the permutation and applies it under the input lock.
extern "C" REX_FUNC(__imp__XamDeviceRemap) {
    band3::input::PlayerRoute route{};
    const auto* list = guestAddress(base,ctx.r3.u32,route.size()*4);
    ctx.r3.u64 = X_ERROR_INVALID_PARAMETER;
    if (!list) return;
    for (auto& source : route) {
        source = uint32_t(list[0])<<24 | uint32_t(list[1])<<16 | uint32_t(list[2])<<8 | list[3];
        list += 4;
    }
    if (band3::input::RemapPlayers(route)) ctx.r3.u64 = X_ERROR_SUCCESS;
}
