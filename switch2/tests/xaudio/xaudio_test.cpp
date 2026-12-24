// SPDX-License-Identifier: GPL-2.0-only
#include <rex/ppc/context.h>
#include "../../guest/xaudio.h"
#include "../../guest/progress.h"
#include "../../audio.h"
#include "../../../src/Audio/master_volume.h"
#include "switch.h"
#include <array>
#include <cassert>
#include <cstdio>
#include <stdexcept>

using namespace band3::nx2;
REX_EXTERN(__imp__XAudioGetSpeakerConfig);
REX_EXTERN(__imp__XAudioOverrideSpeakerConfig);
REX_EXTERN(__imp__XAudioGetVoiceCategoryVolume);
REX_EXTERN(__imp__XAudioRegisterRenderDriverClient);
REX_EXTERN(__imp__XAudioSubmitRenderDriverFrame);
REX_EXTERN(__imp__XAudioUnregisterRenderDriverClient);

namespace {
constexpr unsigned kFn=0x10000, kDriver=0x41550000, kSamples=1024;
alignas(64) std::array<uint8_t,16384> memory;
bool valid(uint32_t address,size_t bytes,bool write) {
    return address < memory.size() && bytes <= memory.size()-address && !(write && address==40);
}
void store(unsigned addr,uint32_t item){
    auto value=std::byteswap(item);
    std::memcpy(memory.data()+addr,&value,4);
}
unsigned read(unsigned addr){
    uint32_t value;
    std::memcpy(&value,memory.data()+addr,4);
    return std::byteswap(value);
}
bool fail_callback=false, inside=false, cancel=false, reject=false;
int sent=0;
void process(PPCContext& ctx,uint8_t* base) {
    assert(!inside && base==memory.data());
    assert(ctx.r1.u64==8192-176 && ctx.lr==0xBCBCBCBC && ctx.r3.u32==32);
    assert(read(ctx.r3.u32)==0x98765432);
    assert(!UnbindXAudio() && PumpXAudio(ctx)==-1);
    if (fail_callback) throw std::runtime_error("synthetic exception");
    inside=true;
    ctx.r3.u64=kDriver;
    if (reject) {
        ctx.r4.u64=0xfffffffcu;
        __imp__XAudioSubmitRenderDriverFrame(ctx,base);
        assert(ctx.r3.u64);
        inside=false;
        return;
    } else if (cancel) {
        __imp__XAudioUnregisterRenderDriverClient(ctx,base);
    } else {
        ctx.r4.u64=kSamples;
        __imp__XAudioSubmitRenderDriverFrame(ctx,base);
        ++sent;
    }
    assert(!ctx.r3.u64);
    inside=false;
}
} // namespace
PPCFuncMapping PPCFuncMappings[]={{kFn,process},{0,nullptr}};

int main() {
    PPCContext ctx{}, worker{};
    auto call=[&](PPCFunc* fn,uint32_t a,uint32_t b=0){
        ctx.r3.u64=a; ctx.r4.u64=b;
        fn(ctx,memory.data());
        return ctx.r3.u64;
    };
    auto put=__imp__XAudioSubmitRenderDriverFrame;
    auto open=__imp__XAudioRegisterRenderDriverClient;
    auto close=__imp__XAudioUnregisterRenderDriverClient;
    auto get=__imp__XAudioGetSpeakerConfig;
    assert(call(get,64)!=0);
    assert(!BindXAudio(memory.data(),valid,40));
    assert(BindXAudio(memory.data(),valid,32));
    assert(!BindXAudio(memory.data(),valid,32));
    for(uint32_t addr:{0u,3u,40u,16384u,0xfffffffcu}) assert(call(get,addr));
    assert(!call(get,64) && read(64)==0x10001);
    assert(!call(__imp__XAudioOverrideSpeakerConfig,0x80000000u));
    assert(!call(get,64) && read(64)==0x80000000u);
    assert(!call(__imp__XAudioGetVoiceCategoryVolume,1,64) && read(64)==0x3f800000);
    store(64,kFn+4); store(68,0x98765432);
    assert(call(open,64,72)!=0 && !mock::opened);
    store(64,kFn);
    assert(call(open,64,32) && call(open,16380,72) && call(open,0xfffffffc,72));
    mock::failures=mock::Init;
    assert(call(open,64,72) && !mock::opened);
    mock::failures=0;
    assert(!call(open,64,72) && read(72)==kDriver);
    assert(call(open,64,72) && call(close,kDriver+1));
    assert(call(put,kDriver+1,kSamples) && call(put,kDriver,0));
    assert(call(put,kDriver,16384-6144+4) && call(put,kDriver,0xfffffffcu));
    band3::audio::SetLevel(50);
    for(unsigned i=0;i<256;++i){
        store(kSamples+i*4,0x3f800000u); // FL +1
        store(kSamples+(256+i)*4,0xbf800000u); // FR -1
    }
    assert(PumpXAudio(worker)==-1);
    worker.r1.u64=8192; worker.lr=0x12345678;
    reject=true;
    assert(PumpXAudio(worker)==8 && mock::pending.empty());
    reject=false;
    assert(PumpXAudio(worker)==8 && sent==8 && mock::pending.size()==8);
    assert(PumpXAudio(worker)==0 && call(put,kDriver,kSamples));
    assert(worker.r1.u64==8192 && worker.lr==0x12345678);
    assert(read(kSamples)==0x3f800000u); // master gain only touches a copy
    for (int i=0;i<750;++i) {
        mock::advance(256);
        assert(PumpXAudio(worker)==1 && mock::pending.size()==8);
    }
    assert(sent==758 && mock::capture.size()==384000);
    // Near-empty queues absorb progressively longer render intervals.
    mock::advance(7*256);
    assert(PumpXAudio(worker)==11 && mock::pending.size()==12);
    mock::advance(11*256);
    assert(PumpXAudio(worker)==15 && mock::pending.size()==16);
    const auto start=mock::frames;
    for(int i=0;i<120;++i){
        mock::advance(14*256); // 74.67 ms between pumps, for nearly 9 s
        assert(PumpXAudio(worker)==14 && mock::pending.size()==16);
        assert(call(put,kDriver,kSamples));
    }
    assert(mock::frames-start==120*14*256 && GetAudioStats().underruns==0);
    // Short intervals must restore the SDK's default eight-block latency.
    for(int depth=16;depth>8;--depth){
        for(int i=0;i<188;++i){
            mock::advance(256);
            assert(PumpXAudio(worker)==(i==187?0:1));
        }
        assert(mock::pending.size()==unsigned(depth-1));
    }
    assert(PumpXAudio(worker)==0 && call(put,kDriver,kSamples));
    mock::advance(8*256);
    assert(PumpXAudio(worker)==12 && GetAudioStats().underruns==1);
    assert(mock::frames==uint64_t(sent-12)*256 && mock::capture.size()==mock::frames*2);
    for(size_t i=0;i<mock::capture.size();i+=2)
        assert(mock::capture[i]==6553 && mock::capture[i+1]==-6553);
    assert(!call(close,kDriver) && !mock::running && mock::pending.empty());
    assert(call(close,kDriver) && call(put,kDriver,kSamples));
    assert(!call(open,64,72));
    assert(PumpXAudio(worker)==8 && mock::pending.size()==8 && !GetAudioStats().underruns);
    PrepareMenuAudio();
    assert(PumpXAudio(worker)==8 && mock::pending.size()==16);
    PrepareMenuAudio();
    assert(PumpXAudio(worker)==0 && mock::pending.size()==16);
    mock::advance(14*256);
    assert(PumpXAudio(worker)==14 && mock::pending.size()==16 && !GetAudioStats().underruns);
    assert(!requestMenuLead.load());
    mock::advance(256);
    cancel=true;
    assert(PumpXAudio(worker)==1 && !mock::running);
    cancel=false;
    assert(!call(open,64,72));
    fail_callback=true;
    bool thrown=false;
    try { (void)PumpXAudio(worker); }
    catch(const std::runtime_error&) { thrown=true; }
    assert(thrown && !mock::running && worker.r1.u64==8192 && worker.lr==0x12345678);
    assert(!call(open,64,72));
    mock::failures=mock::Append;
    assert(call(put,kDriver,kSamples) && !mock::running);
    mock::failures=0;
    assert(UnbindXAudio());
    assert(call(get,64)!=0);
    std::puts("PASS XAudio imports, stereo gain, 120 long intervals, latency recovery, restart and errors");
}
