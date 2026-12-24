// SPDX-License-Identifier: GPL-2.0-only
// Synthetic, host-only XEX import fixture. Link modules.cpp, guestmem/arena.cpp
// and rexfs/mount.cpp with the normal SDK include paths.
#include "modules.h"
#include "../image/metadata.h"
#include "../image/xex.h"
#include <rex/ppc/context.h>
#include <bit>
#include <cassert>
#include <cstdio>
#include <cstring>

namespace band3::nx2 {
REX_EXTERN(__imp__XexGetModuleHandle);
REX_EXTERN(__imp__XexLoadImage);
REX_EXTERN(__imp__XexUnloadImage);
REX_EXTERN(__imp__XexGetProcedureAddress);

void testModules(){
    using namespace image;
    using U=uint32_t;
    constexpr U area=0xa0010000,out=0xc0010100,pc=kCodeBase+16;
    constexpr U h=kGuestHeader,libs=h+32,first=libs+36,second=first+52;
    constexpr U table=kImageBase+kImageSize,variable=kImageBase+0x1200;
    constexpr U invalid=0xc000000d,bad_handle=0xc0000008,missing=0xc0000263;
    guestmem::Arena arena;
    assert(arena.Reserve() && arena.Commit(area,4096) && arena.Commit(h,4096) &&
           arena.Commit(kModuleVariable,4096) && arena.Commit(kCodeBase,4096) &&
           arena.Commit(variable,4096) && arena.Commit(table,4096));
    auto ptr=[&](U a,size_t n){auto* p=arena.Translate(a,n);assert(p);return p;};
    auto put=[&](U at,U x){x=std::byteswap(x);std::memcpy(ptr(at,4),&x,4);};
    auto get=[&](U at){U x;std::memcpy(&x,ptr(at,4),4);return std::byteswap(x);};
    auto name=[&](U at,const char* s){std::memcpy(ptr(at,std::strlen(s)+1),s,std::strlen(s)+1);};
    auto slot=[&](U code,PPCFunc* fn){
        std::memcpy(ptr(table+2*(code-kCodeBase),8),&fn,8);
    };
    auto call=[&](PPCFunc* fn,U a,U b=0,U c=0,U d=0){
        PPCContext ctx{};
        ctx.r3.u64=a;ctx.r4.u64=b;ctx.r5.u64=c;ctx.r6.u64=d;
        fn(ctx,arena.Base());
        return ctx.r3.u64;
    };
    assert(!BindModules(arena,"."));
    put(kModuleEntry+0x58,h);
    put(h,0x58455832);put(h+8,168);put(h+20,1);put(h+24,0x103ff);put(h+28,32);
    put(libs,136);put(libs+4,24);put(libs+8,2);
    name(libs+12,"xam.xex");name(libs+20,"xboxkrnl.exe");
    put(first,52);put(first+36,3);put(first+40,pc);put(first+44,pc+16);
    put(first+48,variable);
    put(second,48);put(second+36,0x10002);put(second+40,pc+32);put(second+44,variable+4);
    put(pc,0x01000032);put(pc+16,0x01000033);put(pc+32,0x01010032);
    put(variable,0x00000034);put(variable+4,kModuleVariable);
    put(kCommandLine,0xaabbccdd);
    assert(!BindModules(arena,".")); // no installed dispatch table
    slot(pc,__imp__XexGetModuleHandle);
    slot(pc+32,__imp__XexLoadImage);
    put(first+40,pc+1);
    assert(!BindModules(arena,"."));
    put(first+40,pc);put(pc,0x01010032);
    assert(!BindModules(arena,"."));
    put(pc,0x01000032);put(second,0xfffffff0);
    assert(!BindModules(arena,"."));
    put(second,48);
    assert(BindModules(arena,".") && !BindModules(arena,"."));
    name(area,"XAM.XEX");
    assert(!call(__imp__XexLoadImage,area,0,0,out));
    const U xam=get(out);
    assert(xam==kModuleVariable+0x800 && get(xam+0x40)==0x20000);
    assert(get(xam+0x24)==0x000e0010 && get(get(xam+0x28))==0x00780061);
    assert(!call(__imp__XexGetModuleHandle,area,out) && get(out)==xam);
    name(area,"xboxkrnl.exe");
    assert(!call(__imp__XexGetModuleHandle,area,out));
    const U kernel=get(out);
    assert(kernel==kModuleVariable+0x900);
    auto lookup=[&](U module,U ordinal){return call(__imp__XexGetProcedureAddress,module,ordinal,out);};
    assert(!lookup(xam,0x32) && get(out)==pc);
    assert(!lookup(kernel,0x32) && get(out)==pc+32);
    assert(lookup(xam,0x33)==missing && !get(out)); // missing dispatch slot
    assert(lookup(xam,0x34)==missing && !get(out)); // data record
    assert(lookup(xam,0x10032)==missing && !get(out)); // never truncate names
    assert(lookup(0,0x32)==missing && !get(out));
    put(out,123);
    assert(lookup(xam+4,0x32)==bad_handle && get(out)==123);
    assert(call(__imp__XexGetProcedureAddress,xam,0x32,table)==invalid);
    assert(call(__imp__XexGetProcedureAddress,xam,0x32,kCommandLine)==invalid);
    assert(!call(__imp__XexUnloadImage,xam) && get(xam+0x40)==0x20000);
    assert(!call(__imp__XexGetModuleHandle,0,out) && get(out)==kModuleEntry);
    name(area,"game:\\default.xex");
    assert(!call(__imp__XexLoadImage,area,0,0,out) && get(out)==kModuleEntry);
    assert(!call(__imp__XexUnloadImage,kModuleEntry));
    assert(call(__imp__XexUnloadImage,kModuleEntry)==bad_handle);
    UnbindModules();
    assert(!get(xam+0x40) && get(kCommandLine)==0xaabbccdd);
    assert(lookup(xam,0x32)==invalid);
    assert(BindModules(arena,".") && !lookup(kernel,0x32));
    UnbindModules();
    std::puts("Resident modules, import ordinals, protected outputs and rebind passed");
}
} // namespace band3::nx2

int main(){band3::nx2::testModules();}
