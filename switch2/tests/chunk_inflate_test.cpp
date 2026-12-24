// SPDX-License-Identifier: GPL-2.0-only
// Link guest/chunk_inflate.cpp and guestmem/arena.cpp. Synthetic tables
// and bit streams only. No archived assets or translated files needed.
#include "guestmem/exports.h"
#include <rex/ppc/context.h>
#include <bit>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

using U=uint32_t;
using B=uint8_t;
using namespace band3::nx2;
namespace {
guestmem::Arena mem;
constexpr U start=0x41000000,span=0x50000,sp=start+0x1000,stream=sp+400;
constexpr U state=start+0x2000,lit=start+0x3000,dist=start+0x4000;
constexpr U input=start+0x10000,output=start+0x30000;
B* at(U addr,U bytes=1){
    auto* p=mem.Translate(addr,bytes);assert(p);return p;
}
void put(U address,U value){
    value=std::byteswap(value);std::memcpy(at(address,4),&value,4);
}
U readWord(U address){
    U v;std::memcpy(&v,at(address,4),4);return std::byteswap(v);
}
void entry(U table,U n,U op,U width,U val){
    put(table+n*4,(op<<24)|(width<<16)|val);
}
PPCContext fixture(U src=input,U bytes=64,U cap=2048){
    std::memset(at(start,span),0,span);
    put(sp-8,0x82b5555c);put(sp+312,0x827cf984);put(sp+472,0x827ca8a0);
    put(stream,src);put(stream+4,bytes);
    put(stream+12,output);put(stream+16,cap);put(stream+28,state);
    put(state+68,lit);put(state+72,dist);put(state+76,2);put(state+80,1);
    // Two literal symbols, a length symbol and a block terminator.
    entry(lit,0,0,2,'A');entry(lit,1,0,2,'B');
    entry(lit,2,16,2,17);entry(lit,3,96,2,0);
    entry(dist,0,16,1,1);entry(dist,1,16,1,2);
    PPCContext c{};
    c.r1.u64=sp;c.r3.u64=stream;c.r9.u64=state;
    c.r30.u64=src-1;c.r23.u64=src+bytes-6;
    c.r24.u64=c.r8.u64=output-1;c.r18.u64=output+cap-258;
    c.r25.u64=lit;c.r26.u64=dist;c.r21.u64=3;c.r22.u64=1;
    return c;
}
}
namespace band3::nx2::guestmem {
B* ServiceBytes(B* base,U addr,size_t bytes){
    return base==mem.Base()?mem.Translate(addr,bytes):nullptr;
}
}
extern "C" bool nx2_chunk_inflate_prefix(PPCContext&,B*) noexcept;
static void unchanged(PPCContext c){
    PPCContext before;
    std::memcpy(&before,&c,sizeof c);
    std::vector<B> snap(at(start),at(start)+span);
    assert(!nx2_chunk_inflate_prefix(c,mem.Base()));
    assert(!std::memcmp(&before,&c,sizeof c));
    assert(!std::memcmp(snap.data(),at(start),span));
}
int main(){
    assert(mem.Reserve() && mem.Commit(start,span));
    auto c=fixture();
    *at(input)=0xe4; // A, B, length 17, distance 2, first bit of end
    *at(input+1)=1;
    assert(nx2_chunk_inflate_prefix(c,mem.Base()));
    assert(!std::memcmp(at(output),"ABABABABABABABABABA",19));
    assert(c.r8.u32==output+18 && c.r30.u32==input+3);
    assert(c.r11.u32==25 && c.r10.u32==3);
    assert(readWord(stream)==input && readWord(stream+12)==output);
    c=fixture(output+2048-64);
    *at(output+2048-64)=0x68; // A, length 17, distance 1, end
    assert(nx2_chunk_inflate_prefix(c,mem.Base()));
    assert(c.r8.u32==output+17);
    for(U i=0;i<18;++i)assert(*at(output+i)=='A');
    c=fixture();entry(lit,0,1,2,4);entry(lit,4,0,1,'Y');
    *at(input)=0x18; // second level literal then end
    assert(nx2_chunk_inflate_prefix(c,mem.Base()));
    assert(c.r8.u32==output && *at(output)=='Y');
    c=fixture(input,64,259);
    assert(nx2_chunk_inflate_prefix(c,mem.Base()));
    assert(c.r8.u32==output); // leave the final 258 bytes to TU5
    c=fixture();
    assert(nx2_chunk_inflate_prefix(c,mem.Base()));
    assert(c.r30.u32+1<=input+64-6 && c.r8.u32>=output);
    std::puts("PASS literals, repeated matches, second-level table, embedded input and final token");
    c=fixture();*at(input)=3;unchanged(c);
    c=fixture();*at(input)=2;unchanged(c); // match before any output
    c=fixture();entry(lit,0,64,2,0);unchanged(c);
    c=fixture();entry(lit,0,1,2,1024);unchanged(c);
    c=fixture();entry(lit,0,0,0,'0');unchanged(c);
    c=fixture();c.r25.u64=output;unchanged(c);
    c=fixture();c.r26.u64=0x50000000;unchanged(c);
    c=fixture();c.r21.u64=2;unchanged(c);
    c=fixture();c.r11.u64=32;unchanged(c);
    c=fixture();c.r10.u64=1;unchanged(c);
    c=fixture();c.r20.u64=1;unchanged(c);
    c=fixture();c.r9.u64=output;unchanged(c);
    c=fixture();c.r3.u64+=4;unchanged(c);
    c=fixture();c.r8.u64=output-2;unchanged(c);
    c=fixture();c.r30.u64=c.r23.u64;unchanged(c);
    c=fixture();c.r1.u64=0;unchanged(c);
    for(U link:{sp-8,sp+312,sp+472}){
        c=fixture();put(link,0);unchanged(c);
    }
    unchanged(fixture(input,20));
    unchanged(fixture(output,64));
    unchanged(fixture(input,64,258));
    std::puts("PASS refusal of wrong caller, invalid input and unsafe ranges with no guest state changes");
    return 0;
}
