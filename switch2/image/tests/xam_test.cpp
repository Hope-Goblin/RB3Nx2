// SPDX-License-Identifier: GPL-2.0-only
// Read-only host ABI test. Pass the local unencrypted Deluxe XEX path.
#include "../metadata.h"
#include "../xam.h"
#include "../xex.h"
#include <rex/ppc/context.h>
#include <cassert>
#include <cstdio>

extern "C" REX_FUNC(__imp__XamGetExecutionId);

namespace {
uint32_t read32(const uint8_t* p) {
    assert(p);
    return uint32_t(p[0])<<24 | uint32_t(p[1])<<16 | uint32_t(p[2])<<8 | p[3];
}
}

int main(int argc,char** argv) {
    using namespace band3::nx2;
    using namespace image;
    assert(argc==2);
    auto path=std::filesystem::absolute(argv[1]).lexically_normal();
    guestmem::Arena arena;
    assert(!BindXam(arena));
    assert(arena.Reserve());
    assert(arena.Commit(kImageBase,kImageSize+4096));
    auto* data=arena.Translate(kImageBase,kImageSize);
    assert(data && Stage(path,std::as_writable_bytes(std::span(data,kImageSize))));
    assert(!BindXam(arena));
    assert(BindMetadata(arena,path));
    constexpr uint32_t stack=0x71000000;
    assert(arena.Commit(stack,4096));
    auto* frame=arena.Translate(stack,4096);
    assert(frame);
    PPCContext ctx{};
    auto call=[&](uint32_t output){
        ctx.r3.u64=output;
        __imp__XamGetExecutionId(ctx,arena.Base());
        return ctx.r3.u64;
    };
    constexpr auto missing=0xc0000225, invalid=0xc000000d, denied=0xc0000005;
    assert(call(stack+80)==missing);
    assert(BindXam(arena) && !BindXam(arena));
    assert(call(stack+80)==0);
    const auto execution=read32(frame+80);
    assert(execution==kGuestHeader+0x1ad4);
    auto* info=arena.Translate(execution,24);
    assert(info && read32(info+12)==0x45410914 && read32(info+4)==0x501);
    assert(call(0)==invalid && call(stack+81)==invalid && call(stack+4096)==denied);
    assert(call(0xfffffffc)==denied && call(kGuestHeader)==denied);
    assert(call(kModuleEntry)==denied && call(kImageBase)==denied);
    assert(call(kImageBase+kImageSize)==denied && call(kImageBase+kImageSize+0x10000000)==denied);
    assert(call(kCodeBase)==denied && call(kCodeBase+0x10000000)==denied);
    assert(call(execution)==denied && read32(info+12)==0x45410914);
    assert(read32(frame+80)==execution);
    UnbindXam();
    assert(call(stack+80)==missing && read32(frame+80)==execution);
    UnbindMetadata();
    std::puts("PASS XamGetExecutionId PPC ABI, true title ID, checked output addresses and lifecycle");
}
