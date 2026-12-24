// SPDX-License-Identifier: GPL-2.0-only
#include "../guestmem/exports.h"
#include "../image/xex.h"
#include <rex/ppc/context.h>
#include <cassert>
#include <cstdio>
#include <stdexcept>
REX_EXTERN(rexcrt_memset);
REX_EXTERN(rexcrt_memchr);
REX_EXTERN(rexcrt_XMemCpy);
REX_EXTERN(rexcrt_memmove);
REX_EXTERN(rexcrt_memcpy_s);

int main(){
    using namespace band3::nx2;
    using namespace guestmem;
    constexpr uint32_t biased=0xffcf4000, physical=0x1fcf5000;
    constexpr uint32_t view=0xa0000000+physical, other=0xc0000000+physical;
    constexpr uint32_t table=image::kImageBase+image::kImageSize;
    Arena memory;
    assert(memory.Reserve() && memory.CommitPhysical(physical,4096));
    assert(memory.Commit(table,4096) && memory.Commit(0x71000000,4096));
    assert(Bind(memory));
    auto* base=memory.Base();
    auto* p=memory.Translate(biased,96);
    assert(p && p==memory.Translate(view,96) && p==memory.Translate(other,96));
    auto call=[&](PPCFunc* f,uint32_t a,uint32_t b,uint32_t c,uint32_t d=0){
        PPCContext ctx{};
        ctx.r3.u64=a;ctx.r4.u64=b;ctx.r5.u64=c;ctx.r6.u64=d;
        f(ctx,base);
        return ctx.r3.u32;
    };
    assert(call(rexcrt_memset,biased,0xabc,96)==biased);
    assert(p[0]==0xbc && p[95]==0xbc && p[96]==0);
    p[19]=7;
    assert(call(rexcrt_memchr,other,7,96)==other+19);
    assert(call(rexcrt_memchr,biased,0,96)==0);
    assert(call(rexcrt_memmove,view+3,biased,40)==view+3 && p[22]==7);
    assert(call(rexcrt_XMemCpy,0x71000000,other,96)==0x71000000);
    assert(*memory.Translate(0x71000000+22,1)==7);
    assert(call(rexcrt_memcpy_s,other,2,0x71000000,96)==22);
    assert(call(rexcrt_memcpy_s,other,96,0x71000000,96)==0);
    assert(call(rexcrt_memset,0,0,0)==0);
    for(auto at:{biased+4095,table,table+0x10000000u,0xffffffffu}){
        bool rejected=false;
        try{call(rexcrt_memset,at,0,4);}catch(const std::runtime_error&){rejected=true;}
        assert(rejected);
    }
    Unbind();
    assert(!ServiceBytes(base,biased,1));
    std::puts("PASS CRT byte operations, overlapping aliases, bounds and dispatch protection");
}
