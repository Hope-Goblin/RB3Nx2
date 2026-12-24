// SPDX-License-Identifier: GPL-2.0-only
// Link with notify.cpp, events.cpp and ../guestmem/arena.cpp using the
// same release include path and compiler flags as events_test.cpp.
#include "notify.h"
#include "events.h"
#include "../image/xex.h"
#include <rex/ppc/context.h>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <thread>

namespace band3::nx2 {
REX_EXTERN(__imp__XamNotifyCreateListener);
REX_EXTERN(__imp__XamShowSigninUI);
REX_EXTERN(__imp__XNotifyGetNext);
REX_EXTERN(__imp__XNotifyPositionUI);
REX_EXTERN(__imp__NtWaitForSingleObjectEx);

void testNotify(){
    using U=std::uint32_t;
    using T=std::uint64_t;
    using namespace std::chrono_literals;
    constexpr U id=0xa0002000,data=id+4,zero=id+8,delay=id+16,alias=0xc0002000;
    constexpr U table=image::kImageBase+image::kImageSize;
    constexpr U timeout=0x102,badHandle=0xc0000008u;
    guestmem::Arena arena;
    assert(!BindNotify(arena) && !BroadcastNotify(18,1));
    assert(arena.Reserve() && arena.Commit(id,4096) && arena.Commit(table,4096));
    assert(arena.Commit(image::kImageBase,4096));
    auto* base=arena.Base();
    auto read=[&](U at){
        auto* p=arena.Translate(at,4);assert(p);
        return (U(p[0])<<24)|(U(p[1])<<16)|(U(p[2])<<8)|p[3];
    };
    auto invoke=[&](PPCFunc* fn,T a,U b=0,U c=0,U d=0){
        PPCContext ctx{};
        ctx.r3.u64=a;ctx.r4.u64=b;ctx.r5.u64=c;ctx.r6.u64=d;
        fn(ctx,base);return ctx.r3.u64;
    };
    auto create=[&](T mask,U v=5){return U(invoke(__imp__XamNotifyCreateListener,mask,v));};
    auto get=[&](U handle,U match=0){return invoke(__imp__XNotifyGetNext,handle,match,id,data);};
    auto poll=[&](U handle){return invoke(__imp__NtWaitForSingleObjectEx,handle,1,0,zero);};
    assert(!create(1) && !CreateManualEvent(arena,false));
    assert(BindEvents(arena) && BindNotify(arena) && !BindNotify(arena));
    const U other=CreateManualEvent(arena,false);
    assert(other && !CloseNotifyHandle(other) && CloseEventHandle(other));
    const U high=create(1ull<<63,100);
    const U pad=create(1),platform=create(167);
    assert(high && pad && platform && pad!=platform);
    assert(poll(high)==timeout && poll(platform)==timeout);
    assert(!poll(pad) && !poll(pad));
    assert(invoke(__imp__XNotifyPositionUI,9)==9 && NotifyPosition()==9);

    // Failed requests must not consume queued notifications. Protect host
    // dispatch memory, executable pages, null, unaligned and mirrored outputs.
    for(U at:{id+4096,id+1,alias,table,table+0x10000000u,image::kImageBase})
        assert(!invoke(__imp__XNotifyGetNext,pad,0,id,at));
    assert(!invoke(__imp__XNotifyGetNext,pad,0,0,data));
    assert(!get(pad,0x345) && !read(id) && !read(data) && !poll(pad));
    assert(get(pad,10) && read(alias)==10 && read(data)==1);
    assert(invoke(__imp__XNotifyGetNext,pad,0,id,0) && read(id)==9);
    for(U expected:{9u,10u,18u,18u,19u,19u}){
        assert(!poll(pad));
        assert(get(pad) && read(id)==expected && read(data)==U(expected==10));
    }
    assert(poll(pad)==timeout && !get(pad) && !read(id) && !read(data));
    assert(!get(platform));

    assert(!invoke(__imp__XamShowSigninUI,1,0));
    for(auto h:{pad,platform}){
        assert(!poll(h) && get(h) && read(id)==10 && read(data)==1);
        assert(!poll(h) && get(h) && read(id)==9 && read(data)==0);
        assert(poll(h)==timeout);
    }
    assert(poll(high)==timeout);

    // Max version is clamped to 10. An area above bit 31 exercises r3.u64.
    constexpr U hi=63u<<25;
    assert(BroadcastNotify(hi|(11u<<16)|2,0x1234));
    assert(!get(high));
    constexpr U valid=hi|(10u<<16)|2;
    assert(BroadcastNotify(valid,0x95ff1080) && !poll(high));
    assert(get(high) && read(id)==valid && read(data)==0x95ff1080);
    assert(!get(pad) && !get(platform));
    assert(BroadcastNotify(18,3) && !poll(pad) && !poll(platform));
    assert(get(pad) && read(id)==18 && read(data)==3);
    assert(get(platform) && read(id)==18 && read(data)==3);
    assert(poll(high)==timeout);

    // A listener wait is manual reset, with the queue and event reset
    // together only when the last entry has been removed.
    auto* deadline=arena.Translate(delay,8);
    T ticks=T(0)-10'000'000;
    for(int i=7;i>=0;--i){deadline[i]=std::uint8_t(ticks);ticks>>=8;}
    std::thread producer([]{std::this_thread::sleep_for(10ms);assert(BroadcastNotify(19,5));});
    const auto result=invoke(__imp__NtWaitForSingleObjectEx,pad,1,0,delay);
    producer.join();
    assert(!result && !poll(pad) && get(pad) && read(id)==19 && read(data)==5);
    assert(poll(pad)==timeout && !poll(platform));
    assert(CloseNotifyHandle(pad) && !CloseNotifyHandle(pad));
    assert(poll(pad)==badHandle && !get(pad) && !read(id) && !read(data));
    const U later=create(1);
    assert(later && poll(later)==timeout);
    UnbindNotify();
    assert(!NotifyPosition() && !BroadcastNotify(9,0) && poll(platform)==badHandle);
    assert(BindNotify(arena));
    assert(!poll(create(1))); // A fresh title gets its startup queue again.
    UnbindNotify();
    assert(UnbindEvents());
    std::puts("PASS XAM startup notifications, filters, aliases, wait, close and restart");
}
}
int main(){band3::nx2::testNotify();}
