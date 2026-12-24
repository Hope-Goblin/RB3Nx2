// SPDX-License-Identifier: GPL-2.0-only
// Build against src/Audio/vorbis_codebook.cpp. Synthetic TU5 tables,
// including packet-end retries and the signed 32-bit look case.
#include "guest/vorbis_bits.h"
#include <array>
#include <cassert>
#include <cstdio>
#include <random>

namespace {
using namespace band3::nx2::vorbis_bits;
using namespace band3::audio;
constexpr U book=0x100,opb=0x140,first=0x200,code=0x800,lengths=0x900,
            values=0x1000,out=0x2000,packet=0x3000;
std::array<B,0x4000> bytes;
U denied=0;
B* map(U p,U n){
    if(!n || p>=bytes.size() || n>bytes.size()-p || (p<=denied && p+n>denied))return nullptr;
    return bytes.data()+p;
}
void put(U addr,U x){write(bytes.data()+addr,x);}
void setReader(U offset,U end,U bit){
    put(opb,offset);put(opb+4,bit);put(opb+8,packet);
    put(opb+12,packet+offset);put(opb+16,end);
}
void table(U dim,U width,U longest,bool direct){
    put(book,dim);put(book+4,8);put(book+8,8);put(book+16,values);
    put(book+20,code);put(book+28,lengths);put(book+32,first);
    put(book+36,width);put(book+40,longest);
    for(U i=0;i<8;++i){
        put(code+4*i,i<<29);
        bytes[lengths+i]=B(longest);
        for(U j=0;j<dim;++j)
            put(values+4*(i*dim+j),std::bit_cast<U>(float(int(i*dim+j)-17)*0.1501f));
    }
    for(U i=0;i<(1u<<width);++i){
        const U prefix=reverse(i)>>29;
        const U span=width>=3?1u:8u>>width;
        const U hint=0x80000000u|(prefix<<15)|(8-prefix-span);
        put(first+4*i,direct && width>=longest?prefix+1:hint);
    }
}
template<bool vector>
void compare(U dim,U width,U longest,U size,U offset,U bit,U count){
    setReader(offset,size,bit);
    std::array<B,Result::limit*4> ref;
    for(U i=0;i<count;++i)
        put(out+4*i,std::bit_cast<U>(float(int(i)-22)*-0.2351f));
    std::memcpy(ref.data(),bytes.data()+out,4*count);
    VorbisCodebook b{int(dim),8,8,values,code,0,lengths,first,int(width),int(longest)};
    VorbisBitReader r{offset,bit,packet,packet+offset,size};
    VorbisGuest guest{bytes.data(),0};
    const int32_t want=vector?VorbisBookDecodevAdd(guest,b,ref.data(),r,int(count)):
                              VorbisDecodePackedEntryNumber(guest,b,r);
    Result got;
    assert(decode<vector>(map,book,opb,out,count,got));
    assert(got.value==want && got.endbyte==r.endbyte && got.endbit==r.endbit && got.ptr==r.ptr);
    assert(read(bytes.data()+opb)==offset && read(bytes.data()+opb+4)==bit);
    got.commit();
    assert(got.matches(uint64_t(int64_t(want))));
    assert(read(bytes.data()+opb+8)==packet && read(bytes.data()+opb+16)==size);
    assert(!std::memcmp(bytes.data()+out,ref.data(),4*count));
}
void reject(U count=12,U destination=out){
    auto before=bytes;
    Result got;
    assert(!decode<true>(map,book,opb,destination,count,got));
    assert(before==bytes);
}
}

int main(){
    std::mt19937 rnd(13894);
    for(U i=0;i<=32;++i)put(values+4*i,VorbisLookMask(i));
    assert(masks(bytes.data()+values) && !masks(nullptr));
    put(values+32,11);
    assert(!masks(bytes.data()+values));
    unsigned comparisons=0;
    for(U dim:{1u,2u,3u,4u,8u,12u,16u})
    for(U width:{2u,3u,7u})
    for(U longest:{3u,12u,32u})
    for(bool direct:{false,true}){
        table(dim,width,longest,direct);
        for(U i=0;i<120;++i){
            const U size=rnd()%180;
            for(U j=0;j<size;++j)bytes[packet+j]=B(rnd());
            const U offset=rnd()%(size+1);
            const U bit=offset<size?rnd()%8:0;
            const U count=(1+rnd()%(Result::limit/dim))*dim;
            compare<false>(dim,width,longest,size,offset,bit,0);
            compare<true>(dim,width,longest,size,offset,bit,count);
            comparisons+=2;
        }
    }
    // A direct prefix, a valid first word followed by an invalid
    // second one, invalid mapping and mismatched reader metadata.
    table(3,3,3,true);
    setReader(0,12,0);
    bytes[packet]=8;
    for(U p:{book,opb,first,lengths,values,packet,out}){
        denied=p;
        reject();
    }
    denied=0;
    put(first+4,9);
    reject();
    put(first+4,0);
    reject();
    put(first+4,0x80000009);
    reject();
    table(3,2,3,false);
    denied=code;
    reject();
    denied=0;
    reject(0);
    reject(13);
    reject(258);
    reject(12,opb);
    reject(12,packet);
    put(opb+4,8);
    reject();
    put(opb+4,0);
    put(opb+12,packet-1);
    reject();
    setReader(0,12,0);
    put(book+36,33);
    reject();
    std::printf("PASS %u Vorbis comparisons, truncation, aliases and transactional fallback\n",comparisons);
}
