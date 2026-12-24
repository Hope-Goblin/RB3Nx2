// SPDX-License-Identifier: GPL-2.0-only
#pragma once
// Bounds-checked NX2 version of src/Audio/vorbis_codebook.cpp. Adapted
// from libvorbis's lib/codebook.c and libogg's src/bitwise.c. Copyright
// (c) 2002-2020 Xiph.org Foundation, see src/ThirdParty/{libvorbis,libogg}/LICENSE.txt.
#include "src/Audio/vorbis_codebook.h"
#include <algorithm>
#include <bit>
#include <cstring>

namespace band3::nx2::vorbis_bits {
using U=uint32_t;
using B=uint8_t;
inline U read(const B* p){
    U x;
    std::memcpy(&x,p,4);
    return std::byteswap(x);
}
inline void write(B* p,U x){
    x=std::byteswap(x);
    std::memcpy(p,&x,4);
}
inline bool masks(const B* table){
    if(!table)return false;
    for(int i=0;i<=32;++i)
        if(read(table+4*i)!=audio::VorbisLookMask(i))return false;
    return true;
}
inline U reverse(U x){
    x=std::byteswap(x);
    x=((x>>4)&0x0f0f0f0fu)|((x&0x0f0f0f0fu)<<4);
    x=((x>>2)&0x33333333u)|((x&0x33333333u)<<2);
    return ((x>>1)&0x55555555u)|((x&0x55555555u)<<1);
}

// Delay publication until the entire operation succeeds. If a mapping,
// hint or code length is unexpected, the guest sees the original reader
// and samples. A genuine end-of-packet error *does* commit partial work.
struct Result {
    static constexpr U limit=256;
    B* reader;
    B* output;
    U endbyte,endbit,ptr,bytes;
    int32_t value;
    B scratch[limit*4];
    void commit() const {
        write(reader,endbyte);
        write(reader+4,endbit);
        write(reader+12,ptr);
        if(bytes)std::memcpy(output,scratch,bytes);
    }
    bool matches(uint64_t ret) const {
        return ret==uint64_t(int64_t(value)) && read(reader)==endbyte && read(reader+4)==endbit &&
               read(reader+12)==ptr && (!bytes || std::memcmp(output,scratch,bytes)==0);
    }
};

template<bool vector,class Map>
bool decode(Map map,U book,U opb,U out,U count,Result& result){
    if(!book || !opb || ((book|opb)&3))return false;
    const B* b=map(book,44);
    B* reader=map(opb,20);
    if(!b || !reader)return false;
    const U used=read(b+8),code=read(b+20),lengths=read(b+28),first=read(b+32);
    const U width=read(b+36),longest=read(b+40);
    if(!used || used>1u<<20 || used>read(b+4) || !code || !lengths || !first ||
       ((code|first)&3) || !width || width>16 || !longest || longest>32)return false;
    const U pos=read(reader),bit=read(reader+4),start=read(reader+8),ptr=read(reader+12),storage=read(reader+16);
    if(!start || uint64_t(start)+storage>UINT32_MAX || ptr!=start+pos || bit>=8 ||
       storage>0x0fffffffu || pos>storage || (pos==storage && bit))return false;
    U dim=1,words=1,values=0;
    result.reader=reader;
    result.bytes=0;
    result.output=nullptr;
    if constexpr(vector){
        dim=read(b);
        values=read(b+16);
        if(!count || count>Result::limit || !dim || dim>16 || count%dim ||
           !values || !out || ((values|out)&3) || uint64_t(values)+4ull*dim*used>1ull<<32)return false;
        words=count/dim;
        result.bytes=count*4;
        result.output=map(out,result.bytes);
        if(!result.output)return false;
    }
    // ServiceBytes checks the committed pages, mapping boundaries and
    // reserved dispatch table. Reject aliasing writes by host address,
    // including the guest's physical mirrors.
    auto overlap=[](const B* x,U xn,const B* y,U yn){
        return uintptr_t(x)<uintptr_t(y)+yn && uintptr_t(y)<uintptr_t(x)+xn;
    };
    auto separate=[&](const B* p,U size){
        return p && !overlap(reader,20,p,size) &&
               (!vector || !overlap(result.output,result.bytes,p,size));
    };
    if((vector && overlap(reader,20,result.output,result.bytes)) || !separate(b,44))return false;
    const U firstBytes=4u<<width;
    const B* fast=map(first,firstBytes);
    const B* len=map(lengths,used);
    if(!separate(fast,firstBytes) || !separate(len,used))return false;
    const B* codes=nullptr;
    const U remaining=storage-pos;
    const U window=std::min(remaining,4*words+1);
    const B* packet=window?map(ptr,window):nullptr;
    if(window && !separate(packet,window))return false;
    if constexpr(vector)std::memcpy(result.scratch,result.output,result.bytes);
    // Validate small value tables once per vector. Never retain pointers
    // between calls. Sparse tables can still fall back to individual rows.
    const B* entries=nullptr;
    if constexpr(vector){
        if(words>2 && 4*dim*used<=16384){
            entries=map(values,4*dim*used);
            if(!separate(entries,4*dim*used))entries=nullptr;
        }
    }
    U cursor=bit;
    result.value=0;
    for(U i=0;i<words;++i){
        const U available=remaining*8-cursor;
        if(!available){result.value=-1;break;}
        const U index=cursor>>3;
        const U size=window-index;
        const B* p=packet+index;
        uint64_t bits=0;
        if(size>=4){
            uint32_t w;
            std::memcpy(&w,p,4);
            if constexpr(std::endian::native==std::endian::big)w=std::byteswap(w);
            bits=w;
            if(size>=5)bits|=uint64_t(p[4])<<32;
        }else{
            for(U j=0;j<size;++j)bits|=uint64_t(p[j])<<(j*8);
        }
        const U look=U(bits>>(cursor&7));
        U lo=0,hi=used;
        bool hit=false;
        if(width<=available){
            const U value=read(fast+4*(look&audio::VorbisLookMask(width)));
            if(!(value&0x80000000u)){
                if(!value || value>used)return false;
                hit=true;
                lo=value-1;
            }else{
                lo=(value>>15)&0x7fffu;
                const U tail=value&0x7fffu;
                if(tail>=used || lo>=used-tail)return false;
                hi=used-tail;
            }
        }
        U taken=std::min(longest,available);
        if(!hit){
            // libogg returns a signed word. The TU5 retry loop reduces
            // a 32-bit look with bit 31 set to 31 bits.
            if(taken==32 && look>>31)taken=31;
            const U test=reverse(look&audio::VorbisLookMask(taken));
            if(!codes && hi-lo>1){
                codes=map(code,used*4);
                if(!separate(codes,used*4))return false;
            }
            while(hi-lo>1){
                const U mid=(lo+hi)>>1;
                if(read(codes+mid*4)>test)hi=mid;
                else lo=mid;
            }
        }
        const U length=len[lo];
        if(!length || length>longest || (hit && length>width))return false;
        if(length>taken){cursor+=taken;result.value=-1;break;}
        cursor+=length;
        if constexpr(vector){
            const B* row=entries?entries+4*dim*lo:map(values+4*dim*lo,4*dim);
            if(!entries && !separate(row,4*dim))return false;
            for(U j=0;j<dim;++j){
                auto* a=result.scratch+4*(i*dim+j);
                const float sum=std::bit_cast<float>(read(row+4*j))+std::bit_cast<float>(read(a));
                write(a,std::bit_cast<U>(sum));
            }
        }else result.value=int32_t(lo);
    }
    result.endbyte=pos+(cursor>>3);
    result.endbit=cursor&7;
    result.ptr=ptr+(cursor>>3);
    return true;
}
}
