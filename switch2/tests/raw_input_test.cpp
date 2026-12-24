// SPDX-License-Identifier: GPL-2.0-only
// Link with guest/xam_input.cpp using the ReXGlue 0.10.1 PPC headers.
#include "guest/xam_input.h"
#include "src/Input/input_system.h"
#include <rex/ppc/context.h>
#include <rex/input/input.h>
#include <rex/system/xtypes.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>

REX_EXTERN(__imp__XamInputRawState);
REX_EXTERN(__imp__XamInputControl);
REX_EXTERN(__imp__XamInputSendStayAliveRequest);
REX_EXTERN(__imp__XamResetInactivity);
REX_EXTERN(__imp__XamEnableInactivityProcessing);
extern "C" void band3_reset_xam_activity();

using rex::X_RESULT;
namespace ri=rex::input;
namespace band3::input {
bool RemapPlayers(const PlayerRoute&){assert(false);return false;}
}
namespace {
bool drop=false;
unsigned queried=0;
}
extern "C" uint32_t band3_nx2_xam_input(Band3InputOp op,uint32_t slot,uint32_t,
                                         uint8_t* out,size_t size) noexcept{
    assert(slot<4);
    queried|=1u<<slot;
    if(slot>=2)return X_ERROR_DEVICE_NOT_CONNECTED;
    if(op==Band3InputOp::Caps){
        assert(out && size==sizeof(ri::X_INPUT_CAPABILITIES));
        ri::X_INPUT_CAPABILITIES caps{};
        caps.type=ri::XINPUT_DEVTYPE_GAMEPAD;
        caps.sub_type=ri::XINPUT_DEVSUBTYPE_DRUM_KIT;
        caps.flags=slot?ri::X_INPUT_CAPS_WIRELESS:0;
        std::memcpy(out,&caps,size);
        return X_ERROR_SUCCESS;
    }
    assert(op==Band3InputOp::State);
    if(drop)return X_ERROR_DEVICE_NOT_CONNECTED;
    if(!out){assert(size==0);return X_ERROR_SUCCESS;}
    assert(size==sizeof(ri::X_INPUT_STATE));
    ri::X_INPUT_STATE state{};
    state.packet_number=0x01234567;
    state.gamepad.buttons=0x2082;
    state.gamepad.left_trigger=0x23;
    state.gamepad.right_trigger=0x45;
    state.gamepad.thumb_lx=0x0123;
    state.gamepad.thumb_ly=-2;
    state.gamepad.thumb_rx=-32768;
    state.gamepad.thumb_ry=32767;
    std::memcpy(out,&state,size);
    return X_ERROR_SUCCESS;
}
int main(){
    constexpr uint32_t addr=0x10003;
    std::array<uint8_t,addr+42> data;
    data.fill(0xcc);
    auto* p=data.data()+addr;
    auto call=[&](PPCFunc* fn,uint32_t a,uint32_t b=0,uint32_t c=0,uint32_t d=0){
        PPCContext ctx{};
        ctx.r3.u64=a;ctx.r4.u64=b;ctx.r5.u64=c;ctx.r6.u64=d;
        fn(ctx,data.data());
        assert(ctx.r4.u64==b && ctx.r5.u64==c && ctx.r6.u64==d);
        return ctx.r3.u32;
    };
    constexpr auto raw=__imp__XamInputRawState;
    constexpr auto control=__imp__XamInputControl;
    constexpr auto stay=__imp__XamInputSendStayAliveRequest;
    const std::array<uint8_t,20> report={0,20,0x82,0x20,0x23,0x45,0x23,0x01,0xfe,0xff,0,0x80,0xff,0x7f};
    for(unsigned slot:{0u,1u}){
        data.fill(0xcc);p[32]=32;
        assert(call(raw,slot,0,0,addr)==X_ERROR_SUCCESS);
        unsigned prefix=slot?4:0;
        assert(p[32]==20+prefix && (!slot || p[1]==1));
        assert(std::equal(report.begin(),report.end(),p+prefix));
        assert(p[-1]==0xcc && p[20+prefix]==0xcc && p[33]==0xcc && p[40]==0xcc);
        assert(p[36]==1 && p[37]==0x23 && p[38]==0x45 && p[39]==0x67);
    }
    data.fill(0xcc);p[32]=23;
    assert(call(raw,1,0,0,addr)==X_ERROR_INSUFFICIENT_BUFFER);
    assert(call(raw,1,0,0,0)==X_ERROR_BAD_ARGUMENTS);
    assert(call(raw,1,0,0,0xfffffff0)==X_ERROR_BAD_ARGUMENTS);
    assert(call(raw,1,0,2,addr)==X_ERROR_INVALID_PARAMETER);
    assert(call(raw,1,0,1,addr)==50 && call(control,1,0,addr)==50);
    assert(call(raw,2,0,0,addr)==X_ERROR_DEVICE_NOT_CONNECTED);
    assert(call(raw,0,0x20,0,addr)==X_ERROR_DEVICE_NOT_CONNECTED);
    assert(call(control,4,0,addr)==X_ERROR_DEVICE_NOT_CONNECTED);
    assert(call(control,1,0,0)==X_ERROR_BAD_ARGUMENTS);
    drop=true;
    assert(call(raw,0,0,0,addr)==X_ERROR_DEVICE_NOT_CONNECTED);
    drop=false;
    p[32]=0xcc;
    assert(std::all_of(data.begin(),data.end(),[](auto b){return b==0xcc;}));
    queried=0;
    assert(call(stay,9)==0 && queried==9);
    assert(call(stay,12)==X_ERROR_DEVICE_NOT_CONNECTED);
    assert(call(stay,16)==X_ERROR_INVALID_PARAMETER);
    assert(call(__imp__XamResetInactivity,23)==23);
    assert(call(__imp__XamEnableInactivityProcessing,0,0)==0);
    assert(call(__imp__XamEnableInactivityProcessing,0,1)==0);
    assert(call(__imp__XamEnableInactivityProcessing,0,2)==0x80070057u);
    band3_reset_xam_activity();
    std::puts("PASS wired/wireless raw reports, packet numbers, disconnects, output rejection, idle and stay-alive");
}
