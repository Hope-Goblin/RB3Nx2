// SPDX-License-Identifier: GPL-2.0-only
#include "xmp.h"
#include "../guestmem/arena.h"
#include <rex/ppc/context.h>
#include <bit>
#include <cassert>
#include <cstdio>
#include <cstring>

extern "C" REX_FUNC(__imp__XMsgInProcessCall);
extern "C" REX_FUNC(__imp__XMsgStartIORequest);
extern "C" REX_FUNC(__imp__XMsgStartIORequestEx);

int main() {
    using namespace band3::nx2;
    constexpr uint32_t pcr=0x70001000,thread=0x70002000,args=0x71000000;
    constexpr uint32_t last=thread+0x160,controller=args+16,locked=args+20;
    constexpr uint32_t bad=0x80070057,unsupported=0x80004001;
    guestmem::Arena arena;
    assert(!BindXmp(arena));
    assert(arena.Reserve() && arena.Commit(pcr,8192) && arena.Commit(args,4096));
    auto write=[&](uint32_t at,uint32_t value) {
        const auto be=std::byteswap(value);
        std::memcpy(arena.Translate(at,4),&be,4);
    };
    auto read=[&](uint32_t at) {
        uint32_t value;
        std::memcpy(&value,arena.Translate(at,4),4);
        return std::byteswap(value);
    };
    PPCContext ctx{};
    ctx.r13.u64=pcr;
    write(pcr+0x100,thread);
    write(last,123);
    auto call=[&](uint32_t msg,uint32_t len=0,uint32_t app=0xfa) {
        ctx.r3.u64=app;ctx.r4.u64=msg;ctx.r5.u64=args;ctx.r6.u64=len;
        __imp__XMsgInProcessCall(ctx,arena.Base());
        return ctx.r3.u64;
    };
    auto request=[&](uint32_t control,uint32_t flag,bool ex=true,
                     uint32_t overlap=0,uint32_t app=0xfa) {
        write(args,2);write(args+4,control);write(args+8,flag);
        ctx.r3.u64=app;ctx.r4.u64=0x7001a;ctx.r5.u64=overlap;
        ctx.r6.u64=args;ctx.r7.u64=12;ctx.r8.u64=0;
        if(ex)__imp__XMsgStartIORequestEx(ctx,arena.Base());
        else __imp__XMsgStartIORequest(ctx,arena.Base());
        return ctx.r3.u64;
    };
    auto query=[&](uint32_t lock) {
        write(args,2);write(args+4,controller);write(args+8,locked);
        write(controller,99);write(locked,99);
        assert(call(0x7001b)==0 && read(controller)==0 && read(locked)==lock);
    };
    assert(call(0x7001b)==bad);
    assert(BindXmp(arena) && !BindXmp(arena));
    query(0);
    assert(read(last)==123);
    assert(request(0,1)==0 && read(last)==0);
    query(1);
    assert(request(4,1)==bad && request(0,2)==bad);
    assert(request(0,0,true,args+128)==unsupported);
    query(1);
    assert(request(4,0)==0);
    query(0);
    assert(request(0,1,false)==0 && request(0,0,false)==0);
    query(0);
    assert(call(0x7001b,12)==0);
    assert(call(0x7001b,8)==bad);
    write(controller,98);write(args+8,args+4096);
    assert(call(0x7001b)==bad && read(controller)==98);
    write(args+8,controller);
    assert(call(0x7001b)==bad && read(controller)==98);
    write(args+8,locked);
    write(args,0);
    assert(call(0x7001b)==unsupported);
    write(args,2);
    assert(call(0x70009,8)==0 && read(controller)==0);
    assert(call(0x70002)==0x80004005);
    assert(call(0x7001b,0,0xee)==0x80070490);
    assert(request(0,1,true,0,0xee)==bad && read(last)==0x490);
    write(pcr+0x100,0);
    assert(request(0,1)==bad);
    query(0);
    write(pcr+0x100,thread);
    assert(request(0,1)==0 && read(last)==0);
    query(1);
    UnbindXmp();
    assert(BindXmp(arena));
    query(0);
    UnbindXmp();
    std::puts("XMP passed: override, both restore paths, idle, LastError, invalid and unsupported I/O");
}
