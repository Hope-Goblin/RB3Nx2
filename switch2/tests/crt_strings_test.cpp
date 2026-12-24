// SPDX-License-Identifier: GPL-2.0-only
// Link guest/crt.cpp with guestmem/{arena,exports}.cpp and the ReXGlue PPC headers.
#include "../guestmem/exports.h"
#include "../image/xex.h"
#include <rex/ppc/context.h>
#include <cassert>
#include <cstring>
#include <cstdio>
#include <stdexcept>
#include <thread>

REX_EXTERN(rexcrt_strncmp);
REX_EXTERN(rexcrt_strncpy);
REX_EXTERN(rexcrt_strcpy_s);
REX_EXTERN(rexcrt_strchr);
REX_EXTERN(rexcrt_strrchr);
REX_EXTERN(rexcrt_strstr);
REX_EXTERN(rexcrt_strtok);
REX_EXTERN(rexcrt__stricmp);
REX_EXTERN(rexcrt_lstrlenA);
REX_EXTERN(rexcrt_lstrcpynA);
REX_EXTERN(rexcrt_lstrcpyA);
REX_EXTERN(rexcrt_lstrcatA);
REX_EXTERN(rexcrt_lstrcmpiA);
extern "C" void band3_reset_crt_strings();

int main(){
    using namespace band3::nx2;
    using namespace guestmem;
    using U=uint32_t;
    constexpr U phys=0x1fcf5000,biased=0xffcf4000,other=0xc0000000+phys;
    constexpr U table=image::kImageBase+image::kImageSize;
    Arena arena;
    assert(arena.Reserve() && arena.CommitPhysical(phys,8192));
    assert(arena.Commit(table,4096) && arena.Commit(0x70000000,4096) && Bind(arena));
    auto* p=reinterpret_cast<char*>(arena.Translate(biased,8192));
    assert(p && arena.Translate(other,8192)==reinterpret_cast<uint8_t*>(p));
    auto call=[&](PPCFunc* f,U a,U b=0,U c=0){
        PPCContext ctx{};
        ctx.r3.u64=0xabcdef0100000000ull|a;ctx.r4.u64=b;ctx.r5.u64=c;
        ctx.r13.u64=0x70000000;
        f(ctx,arena.Base());
        return ctx.r3.u64;
    };
    auto reject=[](auto task){
        try{task();}catch(const std::runtime_error&){return;}
        assert(false);
    };
    constexpr U start=4093,last=8192-6;
    std::memcpy(p+start,"alpha",6);
    std::memcpy(p+last,"alpha",6);
    std::memcpy(p+100,"ph",3);
    std::memcpy(p+110,"ALPHA",6);
    assert(call(rexcrt_strncmp,biased+start,other+last,UINT32_MAX)==0);
    assert(call(rexcrt_strncmp,biased+start,other+110,1)==32);
    assert(call(rexcrt_strncmp,0,0,0)==0);
    assert(call(rexcrt__stricmp,biased+start,other+110)==0);
    assert(call(rexcrt_lstrcmpiA,other+110,biased+last)==0);
    assert(call(rexcrt_lstrlenA,biased+last)==5);
    assert(call(rexcrt_strchr,biased+start,'a')==biased+start);
    assert(call(rexcrt_strrchr,other+last,'a')==other+last+4);
    assert(call(rexcrt_strrchr,biased+start,0)==biased+start+5);
    assert(call(rexcrt_strstr,biased+start,other+100)==biased+start+2);
    assert(!call(rexcrt_strstr,other+last,biased+110));
    assert(call(rexcrt_strstr,other+last,biased+102)==other+last);
    std::memset(p,0x55,32);
    assert(call(rexcrt_strncpy,other,biased+last,3)==other);
    assert(!std::memcmp(p,"alp",3) && p[3]==0x55);
    assert(call(rexcrt_strncpy,biased,other+last,8)==biased);
    assert(!std::memcmp(p,"alpha\0\0",8) && p[8]==0x55);
    assert(call(rexcrt_strcpy_s,biased,5,other+start)==34 && !p[0]);
    assert(call(rexcrt_strcpy_s,biased,6,other+start)==0 && !std::strcmp(p,"alpha"));
    assert(call(rexcrt_strcpy_s,biased,6,0)==22 && !p[0]);
    assert(call(rexcrt_lstrcpyA,other,biased+last)==other);
    assert(call(rexcrt_lstrcatA,biased,other+100)==biased && !std::strcmp(p,"alphaph"));
    assert(call(rexcrt_lstrcpynA,other,biased+last,3)==other && !std::strcmp(p,"al"));
    std::memcpy(p+300,",one,two",9);
    std::memcpy(p+330,"red,blue",9);
    std::memcpy(p+350,",",2);
    assert(call(rexcrt_strtok,other+300,biased+350)==other+301 && p[304]==0);
    std::thread worker([&]{
        assert(call(rexcrt_strtok,0,other+350)==0);
        assert(call(rexcrt_strtok,biased+330,other+350)==biased+330);
        assert(call(rexcrt_strtok,0,other+350)==biased+334);
    });
    worker.join();
    assert(call(rexcrt_strtok,0,other+350)==other+305);
    assert(call(rexcrt_strtok,0,other+350)==0);
    p[304]=',';
    assert(call(rexcrt_strtok,other+300,biased+350)==other+301);
    band3_reset_crt_strings();
    assert(!call(rexcrt_strtok,0,other+350));
    p[8191]='z';
    assert(call(rexcrt_strncmp,other+8191,biased+last,UINT32_MAX)=='z'-'a');
    assert(call(rexcrt_strncpy,biased,other+8191,1)==biased && *p=='z');
    reject([&]{call(rexcrt_lstrlenA,biased+last);});
    reject([&]{call(rexcrt_strncpy,other+8191,biased+start,2);});
    assert(p[8191]=='z');
    for(auto bad:{table,table+0x10000000u,0xffffffffu,0u}){
        reject([&]{call(rexcrt_strrchr,bad,'x');});
        reject([&]{call(rexcrt_strncpy,bad,other+100,1);});
    }
    Unbind();
    std::puts("PASS CRT strings across folded pages, bounded copies, tokenizer workers and invalid memory");
}
