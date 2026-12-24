// SPDX-License-Identifier: GPL-2.0-only
// Compile with ke_events.cpp, ../guestmem/arena.cpp and ReXGlue headers.
#include "ke_events.h"
#include "../image/xex.h"
#include <rex/ppc/context.h>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <stdexcept>

namespace band3::nx2 {
REX_EXTERN(__imp__KeSetEvent);
REX_EXTERN(__imp__KeResetEvent);
REX_EXTERN(__imp__KeWaitForSingleObject);
REX_EXTERN(__imp__KeWaitForMultipleObjects);
namespace {
using U=std::uint32_t;
using T=std::uint64_t;
using B=std::uint8_t;
constexpr U page=0x71000000,manual=0xffcf403c,alias=0xa0000000+0x1fcf503c,
            automatic=page+32,table=page+96,interval=page+128,bad=page+256;
constexpr U poll=page+144,pcr1=0x70001000,pcr2=0x70002000;
constexpr U timeout=258,invalid=0xc000000d,unsupported=0xc00000bb;
guestmem::Arena arena;

template<class Fn>bool rejected(Fn f){
    try{f();}catch(const std::runtime_error&){return true;}
    return false;
}
void put(U at,T value,U count=4){
    auto* p=arena.Translate(at,count);
    assert(p);
    while(count){p[--count]=value&0xff;value>>=8;}
}
U call(PPCFunc* fn,U a,U b=0,U c=0,U d=0,U e=0,U f=0,U g=0,U pcr=pcr1){
    PPCContext ctx{};
    ctx.r13.u64=pcr;
    ctx.r3.u64=a;ctx.r4.u64=b;ctx.r5.u64=c;ctx.r6.u64=d;
    ctx.r7.u64=e;ctx.r8.u64=f;ctx.r9.u64=g;
    fn(ctx,arena.Base());
    return ctx.r3.u32;
}
U single(U address,U time=0,U pcr=pcr1){
    return call(__imp__KeWaitForSingleObject,address,3,1,0,time,0,0,pcr);
}
U multi(U any,U time=poll){
    return call(__imp__KeWaitForMultipleObjects,2,table,any,3,1,0,time);
}
void run(){
    assert(!BindKeEvents(arena));
    assert(arena.Reserve() && arena.Commit(page,4096) && arena.Commit(manual,16));
    constexpr U dispatch=image::kImageBase+image::kImageSize;
    assert(arena.Commit(dispatch,4096));
    assert(BindKeEvents(arena) && !BindKeEvents(arena));
    put(manual+8,manual+8);put(manual+12,manual+8);
    put(automatic,0x01000000);
    put(table,manual);put(table+4,automatic);
    assert(single(manual,poll)==timeout);
    assert(single(manual)==unsupported);
    assert(call(__imp__KeSetEvent,manual,1,0)==0);
    assert(call(__imp__KeSetEvent,alias)==1);
    assert(KeEventSignaled(manual) && KeEventSignaled(alias));
    auto* header=arena.Translate(manual,16);
    assert(header[4]==0 && header[7]==1 && header[8]==0xff && header[15]==0x44);
    assert(single(manual)==0 && single(alias,poll)==0);
    assert(call(__imp__KeResetEvent,alias)==1);
    assert(call(__imp__KeResetEvent,manual)==0);
    assert(call(__imp__KeSetEvent,automatic)==0 && single(automatic)==0);
    assert(single(automatic,poll)==timeout);
    SignalKeEvent(automatic);
    assert(multi(0)==timeout && KeEventSignaled(automatic));
    assert(multi(1)==1 && !KeEventSignaled(automatic));
    SignalKeEvent(manual);SignalKeEvent(automatic);
    assert(multi(1)==0 && KeEventSignaled(automatic));
    assert(multi(0)==0 && !KeEventSignaled(automatic) && KeEventSignaled(manual));
    put(table+4,alias);
    assert(multi(1)==invalid);
    put(table+4,bad);
    put(bad,0x03000000);
    assert(multi(1)==invalid && single(bad,poll)==invalid);
    assert(rejected([]{SignalKeEvent(bad);}));
    put(table+4,automatic);
    assert(single(manual+1,poll)==invalid && single(page+4092,poll)==invalid);
    assert(single(manual,1)==invalid && single(dispatch+0x10000000,poll)==invalid);
    assert(rejected([]{SignalKeEvent(dispatch);}));
    assert(call(__imp__KeWaitForSingleObject,manual,3,1,1,poll)==unsupported);
    assert(call(__imp__KeWaitForMultipleObjects,0,table,1)==invalid);
    assert(call(__imp__KeWaitForMultipleObjects,65,table,1)==invalid);
    assert(call(__imp__KeWaitForMultipleObjects,2,table,2)==invalid);
    SignalKeEvent(manual,false);
    put(interval,1,8);
    assert(single(manual,interval)==timeout);
    put(interval,1ull<<63,8);
    assert(single(manual,interval)==unsupported);
    put(interval,T(0)-10'000,8);
    const auto start=std::chrono::steady_clock::now();
    assert(single(manual,interval)==timeout);
    assert(std::chrono::steady_clock::now()-start>=std::chrono::milliseconds(1));

    SetKeEventPump([](U pcr,U object,T remaining){
        assert(pcr==pcr1 && object==manual && remaining==UINT64_MAX);
        assert(!KeWaitReady(pcr));
        SignalKeEvent(alias);
        SignalKeEvent(manual,false);
        return KeWaitReady(pcr);
    });
    assert(single(manual,poll)==timeout);
    assert(single(manual)==0 && !KeEventSignaled(manual) && !KeWaitReady(pcr1));
    // A handoff for an auto-reset object is consumed only once, FIFO.
    SetKeEventPump([](U pcr,U object,T remaining){
        assert(object==automatic && remaining==UINT64_MAX);
        if(pcr==pcr1){
            assert(single(automatic,0,pcr2)==0);
            return KeWaitReady(pcr1);
        }
        assert(pcr==pcr2);
        SignalKeEvent(automatic);
        assert(KeWaitReady(pcr1) && !KeWaitReady(pcr2) && !KeEventSignaled(automatic));
        SignalKeEvent(automatic);
        return KeWaitReady(pcr2);
    });
    assert(single(automatic)==0 && !KeEventSignaled(automatic));
    SetKeEventPump([](U pcr,U object,T remaining){
        assert(pcr==pcr1 && object==manual && remaining>0 && remaining<=100'000'000);
        SignalKeEvent(automatic);
        return KeWaitReady(pcr);
    });
    put(interval,T(0)-1'000'000,8);
    assert(multi(1,interval)==1 && !KeEventSignaled(automatic));
    SetKeEventPump([](U,U,T)->bool{throw std::runtime_error("Stopped by test");});
    assert(rejected([]{single(manual);}));
    SignalKeEvent(manual);
    assert(!KeWaitReady(pcr1) && single(manual)==0);
    UnbindKeEvents();
    assert(single(manual)==invalid);
    assert(rejected([]{call(__imp__KeResetEvent,manual);}));
    assert(BindKeEvents(arena) && single(automatic)==unsupported);
    UnbindKeEvents();
    std::puts("PASS Ke event layout, manual and auto reset, aliases, waits, timeouts and cooperative handoff");
}
} // namespace
} // namespace band3::nx2
int main(){band3::nx2::run();}
