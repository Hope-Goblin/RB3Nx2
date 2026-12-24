// SPDX-License-Identifier: GPL-2.0-only
// Synthetic records only. Link guest/song_ids.cpp and guestmem/{arena,exports}.cpp.
#include "guest/song_ids.h"
#include "guestmem/exports.h"
#include "image/metadata.h"
#include "image/xex.h"
#include <rex/ppc/context.h>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <stdexcept>

void SongIdFiledHook(PPCRegister&,PPCRegister&);
void SongIdCachedHook(PPCRegister&,PPCRegister&);

int main(){
    using namespace band3::nx2;
    using U=std::uint32_t;
    constexpr U metadata=0xa0010000,alias=0xc0010000,frame=0x71000100;
    constexpr U table=image::kImageBase+image::kImageSize;
    guestmem::Arena arena;
    assert(arena.Reserve());
    for(U addr:{metadata,frame,table,image::kGuestHeader,image::kCodeBase})
        assert(arena.Commit(addr,4096));
    assert(guestmem::Bind(arena));
    auto reject=[](auto fn){
        try{fn();}catch(const std::runtime_error&){return;}
        assert(false);
    };
    PPCRegister id{},object{},stack{};
    auto filed=[&](U addr){
        object.u64=addr;
        SongIdFiledHook(id,object);
        assert(object.u64==addr);
    };
    auto cached=[&](U addr,U sp){
        object.u64=addr;
        stack.u64=sp;
        SongIdCachedHook(object,stack);
        assert(object.u64==addr && stack.u64==sp);
    };
    auto* bytes=arena.Translate(metadata,64);
    assert(bytes);
    std::memset(bytes,0xa5,64);
    reject([&]{filed(metadata);});
    BindSongIds(arena);
    reject([&]{BindSongIds(arena);});
    filed(0);
    cached(0,0);
    id.u64=0xfffffffffedcba98ULL;
    filed(alias);
    assert(id.u64==0xfffffffffedcba98ULL);
    assert(std::memcmp(bytes+0x30,"\xfe\xdc\xba\x98",4)==0);
    filed(metadata);
    auto* key=arena.Translate(frame+84,4);
    assert(key);
    std::memcpy(key,"\x01\x23\x45\x67",4);
    cached(alias,frame);
    assert(std::memcmp(bytes+0x30,key,4)==0);
    for(unsigned i=0;i<64;++i)
        if(i<0x30 || i>=0x34)assert(bytes[i]==0xa5);
    for(U addr:{table,table+0x10000000u,image::kGuestHeader,image::kCodeBase,
                alias+1,alias+4096-0x30,0xffffffe0u})
        reject([&]{filed(addr);});
    reject([&]{cached(metadata,table);});
    reject([&]{cached(metadata,0xffffffb0u);});
    assert(std::memcmp(bytes+0x30,key,4)==0);
    UnbindSongIds();
    reject([&]{filed(metadata);});
    BindSongIds(arena);
    id.u64=0;
    filed(metadata);
    assert(std::memcmp(bytes+0x30,"\0\0\0\0",4)==0);
    UnbindSongIds();
    guestmem::Unbind();
    std::puts("PASS filed and cached song IDs, byte order, aliases, protected ranges and guest restart");
}
