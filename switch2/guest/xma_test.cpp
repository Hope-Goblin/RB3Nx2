// SPDX-License-Identifier: GPL-2.0-only
// Link with xma.cpp, mmio.cpp and guestmem/{arena,exports}.cpp.
#include "xma.h"
#include "../guestmem/exports.h"
#include "../image/xex.h"
#include <rex/ppc/context.h>
#include <rex/system/mmio_handler.h>
#include <array>
#include <cassert>
#include <bit>
#include <cstdio>
#include <cstring>
#include <stdexcept>

REX_EXTERN(__imp__XMACreateContext);
REX_EXTERN(__imp__XMAReleaseContext);
REX_EXTERN(__imp__MmMapIoSpace);
REX_EXTERN(__imp__MmGetPhysicalAddress);

namespace {
using U=uint32_t;
using B=uint8_t;
U read(const B* p){U word;std::memcpy(&word,p,4);return std::byteswap(word);}
void write(B* p,U word){word=std::byteswap(word);std::memcpy(p,&word,4);}
template<class F>void reject(F fn){
    try{fn();}catch(const std::runtime_error&){return;}
    assert(false);
}
}

int main(){
    using namespace band3::nx2;
    using namespace guestmem;
    Arena arena;
    assert(arena.Reserve());
    constexpr U output=0x71010000, phys=0x00e00000, first=0xa0000000+phys;
    constexpr U window=0x7fea0000, table=image::kImageBase+image::kImageSize;
    constexpr U invalid=0xc000000d,exhausted=0xc0000017;
    assert(arena.Commit(output,4096) && arena.Commit(table,4096));
    B* base=arena.Base();
    auto mmio=rex::runtime::MMIOHandler::Install(base,base+kPhysicalBase,base+kArenaBytes,
                                                nullptr,nullptr,nullptr,nullptr);
    assert(mmio && arena.Commit(first+4096,4096));
    assert(!BindXma(arena,*mmio));
    assert(arena.Decommit(first+4096,4096));
    assert(BindXma(arena,*mmio) && !BindXma(arena,*mmio));
    assert(Bind(arena));
    auto load=[&](U offset){
        U v=0;
        assert(mmio->CheckLoad(window+offset,&v));
        return std::byteswap(v);
    };
    auto store=[&](U offset,U value){assert(mmio->CheckStore(window+offset,std::byteswap(value)));};
    auto call=[&](PPCFunc* fn,U a,U b=0,U c=0,U d=0){
        PPCContext ctx{};
        ctx.r3.u64=a;ctx.r4.u64=b;ctx.r5.u64=c;ctx.r6.u64=d;
        fn(ctx,base);return ctx.r3.u32;
    };
    assert(load(0x1800)==phys && load(0x181c)==1);
    assert(mmio->CheckStore(window+0x1804,0x02000000));
    assert(load(0x1804)==2);
    for(unsigned i=1;i<=641;++i)assert(load(0x1818)==i%320);
    assert(load(0x181c)==2);
    for(auto bad:{0x1801u,0x2000u})reject([&]{load(bad);});
    reject([&]{store(0x1800,123);});
    reject([&]{store(0x1940,1);});
    for(U address:{0u,output+1,output+4096,first,table,table+0x10000000})
        assert(call(__imp__XMACreateContext,address)==invalid);
    auto* out=arena.Translate(output,4);
    for(U i=0;i<320;++i){
        assert(!call(__imp__XMACreateContext,output));
        assert(read(out)==first+i*64);
        assert(call(__imp__MmGetPhysicalAddress,read(out))==phys+i*64);
        assert(call(__imp__MmMapIoSpace,2,phys+i*64,64,0x404)==read(out));
    }
    assert(call(__imp__XMACreateContext,output)==exhausted && read(out)==0);
    for(U address:{0u,phys-64,phys+1,phys+320*64})
        reject([&]{call(__imp__MmMapIoSpace,2,address,64,0x404);});
    reject([&]{call(__imp__MmMapIoSpace,2,phys,32,0x404);});
    auto* p=arena.TranslatePhysical(phys,320*64);
    assert(p && p==arena.Translate(first,320*64));
    std::memset(p,0xff,64);
    store(0x1a40,1); // lock
    assert(read(p)==0xffffffff && load(0x1a40)==1);
    reject([&]{store(0x1940,1);}); // reject the malformed ring before any writes
    assert(read(p)==0xffffffff && !load(0x1940));
    store(0x1a80,1);
    assert(read(p)==0x07cfffff && read(p+4)==0x7fffffff);
    assert(read(p+8)==0xfc000020 && read(p+36)==0xffffffe0);
    assert(read(p+28)==0xffffffff && read(p+64)==0);
    store(0x1940,1);
    assert(load(0x1940)==1);
    write(p+319*64,0x00100000);
    write(p+319*64+4,0x80000000);
    reject([&]{store(0x1964,0x80000000);});
    store(0x1aa4,0x80000000);
    assert(!read(p+319*64) && !read(p+319*64+4));
    assert(read(p+319*64+8)==32 && !read(p+318*64+8));
    // One 16-bit frame in a 2 KiB packet. Only new ring blocks may change.
    constexpr U input=0x3000000,ring=input+0x1000;
    assert(arena.CommitPhysical(input,8192));
    auto* data=arena.TranslatePhysical(input,2048);
    auto* audio=arena.TranslatePhysical(ring,4096);
    std::memset(data,0,2048);
    data[0]=4;data[2]=1;data[5]=32;
    auto packet=[&](B* q,bool stereo){
        std::memset(q,0,64);
        write(q,(4u<<27)|(6u<<22)|(1u<<20)|1);
        write(q+4,0x80100000u|(U(stereo)<<29));
        write(q+8,32);write(q+20,input);write(q+28,ring);write(q+36,4);
        std::memset(audio,0x5a,4096);
    };
    packet(p,false);packet(p+64,false);
    write(p+64+28,phys);
    reject([&]{store(0x1940,3);});
    assert((read(p)>>27)==4 && audio[0]==0x5a);
    write(p+64+28,input);
    reject([&]{store(0x1940,3);});
    write(p+64+28,0x20001000);
    reject([&]{store(0x1940,3);});
    store(0x1940,1);
    assert((read(p)>>27)==2 && !(read(p)&0x300000) && read(p+8)==32 && read(p+16)==0x80000000);
    for(U j=0;j<4096;++j)assert(audio[j]==((j<512 || (j>=1024 && j<1536))?0:0x5a));
    packet(p,true);
    store(0x1940,1);
    assert((read(p)>>27)==3 && audio[767]==0 && audio[768]==0x5a);
    write(p+36,3);
    store(0x1940,1);
    assert((read(p)>>27)==0 && audio[768]==0 && audio[1536]==0x5a);
    // The last frame loops once. Each iteration emits just one subframe.
    packet(p,false);
    write(p,read(p)|0x1000);write(p+12,32);write(p+16,32);
    store(0x1940,1);
    assert(!(read(p)&0x3ff000) && (read(p)>>27)==3);
    // A freed input ends that buffer, a freed ring ends the stream.
    packet(p,false);write(p+20,input+0x100000);
    store(0x1940,1);
    assert(!(read(p)&0x300000) && (read(p)>>27)==4 && audio[0]==0x5a && !(read(p+4)>>31));
    packet(p,false);write(p+24,input+0x100000);write(p,read(p)|0x200000);write(p+4,read(p+4)|1);
    store(0x1940,1);
    assert(!(read(p)&0x300000) && (read(p)>>27)==2 && audio[0]==0);
    packet(p,false);write(p+28,input+0x100000);
    store(0x1940,1);
    assert(!(read(p)&0x300000) && !(read(p+4)>>31) && audio[0]==0x5a);
    // A clear must discard a partially consumed stereo tail.
    packet(p,true);store(0x1940,1);store(0x1a80,1);
    write(p+4,read(p+4)|0x80000000);
    store(0x1940,1);
    assert((read(p)>>27)==0);
    store(0x1804,3);
    assert(load(0x1804)==3);
    assert(call(__imp__XMAReleaseContext,first+1)==invalid);
    assert(call(__imp__XMAReleaseContext,first+0x20000000)==0);
    for(U i=0;i<64;++i)assert(p[i]==0);
    assert(call(__imp__XMAReleaseContext,first)==invalid);
    reject([&]{call(__imp__MmMapIoSpace,2,phys,64,0x404);});
    assert(!call(__imp__XMACreateContext,output) && read(out)==first);
    Unbind();
    UnbindXma();
    assert(!arena.Translate(first,64));
    reject([&]{load(0x1800);});
    assert(BindXma(arena,*mmio) && load(0x1818)==1);
    assert(!load(0x1804));
    UnbindXma();
    std::puts("PASS 320 XMA contexts, MMIO, muted ring wrap, stereo tail, loop, batch validation and reset");
}
