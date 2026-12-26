// SPDX-License-Identifier: BSD-3-Clause
// Timing-only XMA output for targets without the ReXGlue FFmpeg decoder.
// Packet layout and subframe accounting follow Xenia / ReXGlue 0.10.1
// audio/xma_context.cpp and audio/xma/helpers.h. See ../vendor/rexglue/LICENSE.
// No audio is decoded here. Advance at the rate the mixer consumes the
// output ring, writing silence only to its newly produced blocks.
#pragma once
#include "../guestmem/arena.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>

namespace band3::nx2::xmatime {
using U=uint32_t;
using B=uint8_t;
constexpr U bits=16384,offsetMask=0x03ffffff;
struct Tail { U left{},skip{}; };
struct Plan {
    U flags{},config{},cursor{},stream{},mask{};
    B* ring{};
    Tail tail{};
    bool active{};
    bool lost{}; // the title had already freed a buffer
};
inline B* span(guestmem::Arena& arena,U start,U len,U reserved,U reservedBytes){
    if(!start || !len || start>=guestmem::kPhysicalBytes || len>guestmem::kPhysicalBytes-start ||
       (start<reserved+reservedBytes && start+len>reserved))
        throw std::runtime_error("Invalid XMA physical range");
    return arena.TranslatePhysical(start,len);
}
inline U firstBit(const B* src){
    return 32+(((src[0]&3u)<<13)|(U(src[1])<<5)|(src[2]>>3));
}
inline U bit(const B* packet,U offset){
    return (packet[offset/8]>>(7-(offset%8)))&1;
}
inline Plan prepare(guestmem::Arena& arena,const std::array<U,10>& d,Tail tail,
                    U reserved,U reservedBytes){
    Plan p{d[0],d[1],d[2],d[4],0,nullptr,tail};
    if(!(p.config>>31) || (!(p.flags&0x300000) && !tail.left))return p;
    const U capacity=(p.flags>>22)&31,rd=d[9]&31,wr=p.flags>>27;
    if(capacity<2 || rd>=capacity || wr>=capacity || (d[7]&1) || (d[2]&~offsetMask))
        throw std::runtime_error("Invalid XMA ring or error status");
    // Leaving a song can free a sound's buffers just before its last kick. The
    // console's decoder reads whatever is left there. Nothing is heard here, so
    // end the stream and let the title release the context.
    p.ring=span(arena,d[7],capacity*256,reserved,reservedBytes);
    if(!p.ring){
        p.active=p.lost=true;
        p.flags&=~0x300000u;p.config&=0x7fffffffu;p.tail={};
        return p;
    }
    std::array<B*,2> inputs{};
    for(U i=0;i<2;++i)if(p.flags&(0x100000u<<i)){
        const U n=(d[i]&4095)*2048,addr=d[5+i];
        inputs[i]=span(arena,addr,n,reserved,reservedBytes);
        if(!inputs[i]){p.lost=true;p.flags&=~(0x100000u<<i);continue;}
        if(addr<d[7]+capacity*256 && addr+n>d[7])throw std::runtime_error("Overlapping XMA buffers");
    }
    p.active=true;
    const U channels=1+((p.config>>29)&1),padding=(p.config>>24)&7;
    const U quantum=std::max(1u,(p.config>>20)&15);
    U available=capacity-1-((wr+capacity-rd)%capacity),pos=wr;
    auto swap=[&](){
        p.flags&=~(0x100000u<<(p.stream>>31));
        p.stream^=0x80000000u;p.cursor=32;
    };
    // Bound empty/continuation packets and loops even for malformed data.
    for(U n=0;n<128 && available>=quantum+padding;++n){
        if(p.tail.left){
            U blocks=std::min(quantum,p.tail.left);
            for(U j=0;j<blocks;++j){
                p.mask|=1u<<pos;
                pos=(pos+1)%capacity;
            }
            p.tail.left-=blocks;
            available-=blocks;
            if(!p.tail.left)available-=padding;
            continue;
        }
        if(!(p.flags&0x300000))break;
        U i=p.stream>>31;
        if(!(p.flags&(0x100000u<<i))){swap();continue;}
        U packets=d[i]&4095,index=p.cursor/bits;
        if(index>=packets){swap();continue;}
        const B* src=inputs[i]+index*2048;
        U off=std::max(p.cursor%bits,firstBit(src));
        auto next=[&](){
            U following=index+1+(src[3]==255?0:src[3]);
            if(following>=packets)swap();
            else p.cursor=following*bits+32;
        };
        if(src[3]==255 || off+15>bits){next();continue;}
        U length=0;
        for(U j=0;j<15;++j)length=(length<<1)|bit(src,off+j);
        if(length<16 || length==32767){next();continue;}
        U loops=(p.flags>>12)&255;
        const bool end=loops && index*bits+off==std::max(32u,d[4]&offsetMask);
        U subframes=end?1+((d[1]>>12)&3):4;
        p.tail.left=(subframes-std::min(p.tail.skip,subframes))*channels;
        p.tail.skip=0;
        if(end){
            p.cursor=std::max(32u,d[3]&offsetMask);
            p.tail.skip=std::min(4u,(d[1]>>17)&7);
            if(loops<255)p.flags-=1u<<12;
        }else if(off+length+15<=bits && bit(src,off+length-1)){
            p.cursor=index*bits+off+length;
        }else next();
    }
    p.flags=(p.flags&0x07ffffffu)|(pos<<27);
    if(pos==rd && !(p.flags&0x300000) && !p.tail.left)p.config&=0x7fffffffu;
    return p;
}
} // namespace band3::nx2::xmatime
