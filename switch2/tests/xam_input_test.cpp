// SPDX-License-Identifier: GPL-2.0-only
// Guest-facing ABI tests use the official PPCContext and a synthetic buffer.
#include <rex/ppc/context.h>
#include "guest/xam_input.h"
#include "startup_log.h"
#include "rex_input.h"
#include "src/Input/xinput_state.h"
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <thread>
#include <vector>

REX_EXTERN(__imp__XamInputGetState);
REX_EXTERN(__imp__XamInputGetCapabilities);
REX_EXTERN(__imp__XamInputGetCapabilitiesEx);
REX_EXTERN(__imp__XamInputSetState);
REX_EXTERN(__imp__XamInputGetKeystroke);
REX_EXTERN(__imp__XamDeviceRemap);
using namespace band3::nx2;
using namespace band3::input;
using rex::X_RESULT;
namespace ri = rex::input;

#ifdef BAND3_NX2_XAM_TEST_CLOCK
static uint64_t traceMillis=0;
extern "C" uint64_t band3_input_test_millis(){return traceMillis;}
extern "C" void band3_reset_xam_activity();
#endif

int main(int argc,char** argv) {
    constexpr auto state=__imp__XamInputGetState;
    constexpr auto caps=__imp__XamInputGetCapabilities;
    constexpr auto key=__imp__XamInputGetKeystroke;
    constexpr auto rumble=__imp__XamInputSetState;
    // Exercise unaligned buffers in both the miniature flat host view and
    // the first valid region of the Switch 2 guest address map.
#ifdef __SWITCH2__
    constexpr uint32_t pos=0x1000f;
#else
    constexpr uint32_t pos=15;
#endif
    std::array<uint8_t,pos+64> bytes;
    bytes.fill(0xaf);
    auto call=[&](PPCFunc* f,uint32_t player,uint32_t flags,uint32_t address,uint32_t extra=0) {
        PPCContext ctx{};
        ctx.r3.u64=0x1234567800000000ull | player;
        ctx.r4.u64=flags;
        ctx.r5.u64=address;
        ctx.r6.u64=extra;
        f(ctx,bytes.data());
        assert(ctx.r4.u64==flags && ctx.r5.u64==address && ctx.r6.u64==extra);
        return ctx.r3.u64;
    };
    auto wire=[&]<class T>(T& value){
        std::memcpy(&value,bytes.data()+pos,sizeof(T));
        assert(bytes[pos-1]==0xaf && bytes[pos+sizeof(T)]==0xaf);
        bytes.fill(0xaf);
    };
    PrepareInputSystem(nullptr);
    std::array<PadInfo,4> pads{};
    pads[0].connected=pads[1].connected=true;
    pads[0].connection=10; pads[1].connection=11;
    pads[0].buttons=xbox::kButtonA;
    auto publish=[&]{ PublishPads(pads,{7,8,7,7}); };
    publish();
    assert(call(state,0,1,pos)==X_ERROR_DEVICE_NOT_CONNECTED);
    auto owner=CreateInputSystem(false);
    auto* system=GameInputSystem();
    assert(owner && system);
    assert(call(state,0,1,0)==X_ERROR_SUCCESS);
    assert(call(caps,0,0,0)==X_ERROR_BAD_ARGUMENTS);
    assert(call(key,0,0,0)==X_ERROR_BAD_ARGUMENTS);
    assert(call(rumble,0,0,0)==X_ERROR_BAD_ARGUMENTS);
    assert(call(state,0,0,0xfffffff1u)==X_ERROR_BAD_ARGUMENTS);
    assert(call(caps,0,0,0xffffffedu)==X_ERROR_BAD_ARGUMENTS);
#ifdef __SWITCH2__
    assert(call(state,0,1,15)==X_ERROR_BAD_ARGUMENTS);
    for(uint32_t end:{0x7f000000u,0x80000000u,0x90000000u,0xa0000000u,
                      0xc0000000u,0xe0000000u,0xfffff000u}){
        assert(call(state,0,1,end-15u)==X_ERROR_BAD_ARGUMENTS);
        assert(call(caps,0,1,end-19u)==X_ERROR_BAD_ARGUMENTS);
        assert(call(rumble,0,0,end-3u)==X_ERROR_BAD_ARGUMENTS);
    }
#endif
    assert(call(state,4,1,pos)==X_ERROR_DEVICE_NOT_CONNECTED);
    assert(call(caps,2,1,pos)==X_ERROR_DEVICE_NOT_CONNECTED);
    assert(call(state,0,2,pos)==X_ERROR_DEVICE_NOT_CONNECTED);
    assert(call(caps,0,0x20,pos)==X_ERROR_DEVICE_NOT_CONNECTED);
    assert(band3_nx2_xam_input(Band3InputOp::Caps,0,0,bytes.data(),19)==X_ERROR_BAD_ARGUMENTS);
    PPCContext bad{};
    bad.r5.u64=pos;
    state(bad,nullptr);
    assert(bad.r3.u64==X_ERROR_BAD_ARGUMENTS);
    assert(std::all_of(bytes.begin(),bytes.end(),[](uint8_t b){return b==0xaf;}));
    ri::X_INPUT_CAPABILITIES c{};
    ri::X_INPUT_STATE s{};
    ri::X_INPUT_KEYSTROKE k{};
    assert(call(caps,0xff,1,pos)==X_ERROR_SUCCESS);
    wire(c);assert(LoadCaps(c)==GuitarCaps());
    assert(call(caps,1,1u<<30,pos)==X_ERROR_SUCCESS);
    wire(c);assert(LoadCaps(c)==GuitarCaps());
    assert(call(__imp__XamInputGetCapabilitiesEx,97,1,1,pos)==X_ERROR_SUCCESS);
    wire(c);assert(LoadCaps(c)==DrumCaps());
    assert(call(state,0,1,pos)==X_ERROR_SUCCESS);
    wire(s);assert(s.gamepad.buttons==0); // held during handoff
    pads[0].buttons=0;publish();
    assert(call(state,0,1,pos)==X_ERROR_SUCCESS);
    wire(s);
#ifdef BAND3_NX2_XAM_TEST_CLOCK
    assert(argc==2);
    startupLog.path=argv[1];
    auto lines=[]{
        std::ifstream file(startupLog.path);
        std::vector<std::string> result;
        for(std::string row;std::getline(file,row);)result.push_back(row);
        return result;
    };
    auto poll=[&](uint64_t ms,uint16_t mask){
        traceMillis=ms;
        pads[0].buttons=mask;publish();
        assert(call(state,0,1,pos)==X_ERROR_SUCCESS);
        wire(s);assert(s.gamepad.buttons==mask);
    };
    band3_reset_xam_activity();
    // Connectivity probes and the second player must never create P1 log entries.
    assert(call(state,0,1,0)==X_ERROR_SUCCESS && call(state,1,1,pos)==X_ERROR_SUCCESS);
    wire(s);assert(lines().empty());
    poll(0,0);
    for(unsigned i=1;i<=40;++i)poll(i*40,i%2?xbox::kDpadDown:0);
    poll(1999,0);assert(lines().size()==1);
    poll(2000,0);
    auto logged=lines();
    assert(logged.size()==2 && logged[1].find("report 43,")!=std::string::npos);
    assert(logged[1].find("changes 40 30=0002 31=0000")!=std::string::npos);
    assert(logged[1].ends_with(" 40=0002 41=0000"));
    poll(2145,xbox::kButtonA);poll(2290,0);poll(4000,0);
    logged=lines();
    assert(logged.size()==3 && logged[2].ends_with("changes 2 44=1000 45=0000"));
    poll(18999,0);assert(lines().size()==3);
    poll(19000,0);logged=lines();assert(logged.size()==4 && logged.back().ends_with("changes 0"));
    band3_reset_xam_activity();
    poll(19001,0);logged=lines();assert(logged.size()==5 && logged.back().find("report 1,")!=std::string::npos);
    std::puts("PASS sustained P1 logging, 40 transitions, rate limit, heartbeat, probes and reset");
#endif
    while(call(key,0,0,pos)==X_ERROR_SUCCESS)wire(k);
    pads[0].buttons=xbox::kButtonA | xbox::kDpadUp;
    pads[0].zr=true;
    publish();
    assert(call(state,0,1,pos)==X_ERROR_SUCCESS);
    assert(bytes[pos+4]==0x10 && bytes[pos+5]==1); // big-endian XInput buttons
    wire(s);
    const auto decoded=DecodeGuitar(LoadGamepad(s.gamepad));
    assert(decoded.strum_up && decoded.frets[kGreen] && decoded.whammy>.99f);
    assert(call(key,0,1,pos)==X_ERROR_SUCCESS);
    wire(k);assert(k.user_index==0 && k.flags==ri::X_INPUT_KEYSTROKE_KEYDOWN);
    assert(call(rumble,0,0,pos)==X_ERROR_FUNCTION_FAILED);
    assert(std::all_of(bytes.begin(),bytes.end(),[](uint8_t b){return b==0xaf;}));
    AddGameInputBlocker(*system);
    assert(call(state,0,1,pos)==X_ERROR_SUCCESS);
    wire(s);assert(s.packet_number==0 && s.gamepad.buttons==0);
    RemoveGameInputBlocker(*system);
    pads[1].buttons=xbox::kButtonB|xbox::kLeftShoulder;
    publish();
    assert(call(__imp__XamDeviceRemap,0,0,0)==X_ERROR_INVALID_PARAMETER);
    assert(call(__imp__XamDeviceRemap,0xfffffff1u,0,0)==X_ERROR_INVALID_PARAMETER);
    std::fill_n(bytes.begin()+pos,16,0);
    assert(call(__imp__XamDeviceRemap,pos,0,0)==X_ERROR_INVALID_PARAMETER);
    bytes[pos+3]=1; bytes[pos+11]=2; bytes[pos+15]=3;
    assert(call(__imp__XamDeviceRemap,pos,0,0)==X_ERROR_SUCCESS);
    bytes.fill(0xaf);
    assert(call(state,0,1,pos)==X_ERROR_SUCCESS);
    wire(s);const auto drum=DecodeDrums(LoadGamepad(s.gamepad),DrumCaps());
    assert(drum.pads[0]==127 && drum.kick1);
    auto reader=[&]{
        std::array<uint8_t,pos+64> local{};
        for(unsigned n=0;n<1000;++n){
            PPCContext ctx{};
            ctx.r3.u64=0;ctx.r4.u64=1;ctx.r5.u64=pos;
            state(ctx,local.data());
            assert(ctx.r3.u64==X_ERROR_SUCCESS);
        }
    };
    std::thread a(reader), b(reader);
    for(unsigned n=0;n<400;++n){pads[1].buttons=n%2?xbox::kButtonB:0;publish();}
    a.join();b.join();
    // Read a standard Xbox pad through the remapped slot. The title,
    // rather than the instrument encoder, owns Deluxe's trigger layout.
    pads[1].buttons=0;
    PublishPads(pads,{7,1,7,7});
    assert(call(caps,0,1,pos)==X_ERROR_SUCCESS);
    wire(c);assert(LoadCaps(c).sub_type==kSubtypeGamepad);
    assert(call(state,0,1,pos)==X_ERROR_SUCCESS);
    wire(s);assert(LoadGamepad(s.gamepad)==Gamepad360{});
    pads[1].buttons=xbox::kRightShoulder|xbox::kButtonA;
    pads[1].zl=true;
    pads[1].y=-26913;
    PublishPads(pads,{7,1,7,7});
    assert(call(state,0,1,pos)==X_ERROR_SUCCESS);
    wire(s);
    const auto pad=LoadGamepad(s.gamepad);
    assert(pad.buttons==(xbox::kRightShoulder|xbox::kButtonA) &&
           pad.left_trigger==255 && !pad.right_trigger && pad.thumb_ly==-26913);
#ifdef BAND3_NX2_XAM_TEST_CLOCK
    pads[1].zr=true;
    PublishPads(pads,{7,1,7,7});
    traceMillis+=2500;
    assert(call(state,0,1,pos)==X_ERROR_SUCCESS);
    wire(s);assert(LoadGamepad(s.gamepad).right_trigger==255);
    assert(lines().back().ends_with("=1200+LT+RT"));
#endif
    std::puts("PASS remapped gamepad subtype, buttons, trigger axes and stick through XAM");
    pads[1]={}; publish();
    assert(call(state,0,1,0)==X_ERROR_DEVICE_NOT_CONNECTED);
    owner->Shutdown();
    assert(call(state,1,1,pos)==X_ERROR_DEVICE_NOT_CONNECTED);
    owner.reset();
    CloseLauncherInput();
    std::puts("PASS XAM PPC registers, 6 guest input exports, bounds, slot remap, guitar/drums, 2000 concurrent polls");
}
