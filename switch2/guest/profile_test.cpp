// SPDX-License-Identifier: GPL-2.0-only
// Link profile.cpp and ../guestmem/arena.cpp against ReXGlue 0.10.1 headers.
#include "profile.h"
#include "../guestmem/arena.h"
#include "../image/metadata.h"
#include "../image/xex.h"
#include <rex/ppc/context.h>
#include <algorithm>
#include <bit>
#include <cassert>
#include <cstdio>
#include <cstring>

REX_EXTERN(__imp__XamUserGetSigninState);
REX_EXTERN(__imp__XamUserGetSigninInfo);
REX_EXTERN(__imp__XamUserGetXUID);
REX_EXTERN(__imp__XamUserGetName);
REX_EXTERN(__imp__XamUserGetDeviceContext);
REX_EXTERN(__imp__XamUserCheckPrivilege);
REX_EXTERN(__imp__XamUserAreUsersFriends);
REX_EXTERN(__imp__XamUserReadProfileSettings);
REX_EXTERN(__imp__XamVoiceCreate);
REX_EXTERN(__imp__XamVoiceClose);
REX_EXTERN(__imp__XamVoiceHeadsetPresent);
REX_EXTERN(__imp__XamVoiceSubmitPacket);
REX_EXTERN(__imp__MicDeviceRequest);
REX_EXTERN(__imp__RmcDeviceRequest);

int main(){
    using namespace band3::nx2;
    using U=uint32_t;
    constexpr U absent=0x80070525,invalid=0x80070057,disconnected=0x8007048f;
    constexpr U missing=1317,bad=87,short_buffer=122;
    constexpr U page=0x71000000,out=page+64,ids=page+128,size=page+144,buffer=page+256;
    constexpr U table=image::kImageBase+image::kImageSize;
    constexpr U phys=0xa0481000,alias=0xe0480000;
    guestmem::Arena arena;
    assert(!BindProfile(arena));
    assert(arena.Reserve() && arena.Commit(page,4096));
    assert(arena.Commit(phys,4096) && arena.Commit(table-4096,8192));
    assert(arena.Commit(image::kGuestHeader,4096));
    auto* base=arena.Base();
    auto* data=arena.Translate(out,48);
    auto* settings=arena.Translate(buffer,256);
    auto read=[&](U addr){
        U n;std::memcpy(&n,arena.Translate(addr,4),4);return std::byteswap(n);
    };
    auto write=[&](U addr,U value){
        U be=std::byteswap(value);std::memcpy(arena.Translate(addr,4),&be,4);
    };
    PPCContext ctx{};
    auto call=[&](PPCFunc* f,U user,U a=0,U b=0,U c=0,U d=0){
        ctx.r3.u64=user;ctx.r4.u64=a;ctx.r5.u64=b;ctx.r6.u64=c;ctx.r7.u64=d;
        f(ctx,base);return ctx.r3.u32;
    };
    assert(call(__imp__XamUserGetSigninInfo,0,0,out)==invalid);
    assert(BindProfile(arena) && !BindProfile(arena));
    for(U slot=0;slot<4;slot++){
        assert(call(__imp__XamUserGetSigninState,slot)==0);
        std::memset(data,0xac,48);
        assert(call(__imp__XamUserGetSigninInfo,slot,0,out)==absent);
        assert(ctx.r3.s64==std::bit_cast<int32_t>(absent));
        assert(std::all_of(data,data+40,[](uint8_t x){return x==0;}));
        assert(data[40]==0xac);
        for(auto mask:{1u,2u,3u,4u,7u}){
            std::memset(data,0xac,48);
            assert(call(__imp__XamUserGetXUID,slot,mask,out)==absent);
            assert(ctx.r3.s64==std::bit_cast<int32_t>(absent));
            assert(!read(out) && !read(out+4) && data[8]==0xac);
        }
        assert(call(__imp__XamUserGetName,slot,out+8,16)==absent && data[8]==0xac);
        assert(ctx.r3.u64==absent);
        for(auto kind:{1u,4u}){
            write(out,0xdeadbeef);
            assert(call(__imp__XamUserGetDeviceContext,slot,kind,out)==disconnected && !read(out));
            assert(ctx.r3.s64==std::bit_cast<int32_t>(disconnected));
        }
        write(out,1);
        assert(call(__imp__XamUserCheckPrivilege,slot,0xff,out)==missing && !read(out));
        write(out,1);
        assert(call(__imp__XamUserAreUsersFriends,slot,ids,1,out,0)==missing && !read(out));
        write(out,1);
        assert(call(__imp__XamUserAreUsersFriends,slot,ids,1,0,out)==missing && read(out)==1);
    }
    assert(call(__imp__XamUserAreUsersFriends,1,ids,1,out,size)==bad);
    assert(call(__imp__XamUserAreUsersFriends,1,ids,1,0,0)==bad);
    assert(call(__imp__XamUserGetSigninState,0xff)==0);
    assert(call(__imp__XamUserGetXUID,4,7,out)==invalid);
    assert(call(__imp__XamUserGetXUID,0,0,out)==invalid);
    assert(call(__imp__XamUserGetName,4,out,16)==invalid);
    write(phys,1);
    assert(call(__imp__XamUserCheckPrivilege,0xff,0xff,alias)==0 && !read(phys));
    assert(call(__imp__XamUserCheckPrivilege,4,0xff,alias)==bad);
    write(table,0xaaaa5555);
    for(U p:{0u,page+4096-36,page+2,table,table+0x10000000u,table-4,image::kGuestHeader}){
        assert(call(__imp__XamUserGetSigninInfo,0,0,p)==invalid);
    }
    assert(read(table)==0xaaaa5555);
    ctx.r3.u64=0;ctx.r4.u64=1;ctx.r5.u64=out;
    __imp__XamUserGetXUID(ctx,base+4);
    assert(ctx.r3.u32==invalid);

    // Header + three 40-byte entries. Strings and binary add variable data.
    write(ids,0x10040001);write(ids+4,0x40100002);write(ids+8,0x60200003);
    auto query=[&](U index,U count,U capacity,U dst,U xuid_count=0,U xuids=0){
        write(size,capacity);
        ctx.r8.u64=ids;ctx.r9.u64=size;ctx.r10.u64=dst;
        return call(__imp__XamUserReadProfileSettings,0xfffe07d1,index,xuid_count,xuids,count);
    };
    assert(query(0xff,3,0,0)==short_buffer && read(size)==176);
    assert(query(0,3,175,buffer)==short_buffer && read(size)==175);
    std::memset(settings,0xef,256);
    assert(query(0,3,176,buffer)==missing && read(size)==176);
    assert(query(0xff,3,176,buffer,1,out)==missing);
    assert(std::all_of(settings,settings+256,[](uint8_t x){return x==0xef;}));
    assert(query(0,3,176,0)==bad);
    assert(query(0,3,176,page+4096-128)==bad);
    assert(query(0,0,0,0)==bad && query(0,33,0,0)==bad);
    assert(query(0,3,0,0,1,0)==bad && query(0,3,0,0,0,out)==bad);
    assert(query(0,3,0,0,2,out)==bad && query(5,3,0,0)==bad);
    for(U slot=0;slot<4;slot++){
        write(phys,0xdeadbeef);
        assert(call(__imp__XamVoiceCreate,slot,15,alias)==0x80070005);
        assert(ctx.r3.s32<0 && !read(phys));
    }
    assert(call(__imp__XamVoiceCreate,4,15,out)==invalid);
    assert(call(__imp__XamVoiceCreate,0,15,0)==invalid);
    assert(call(__imp__XamVoiceCreate,0,15,table)==invalid && read(table)==0xaaaa5555);
    assert(call(__imp__XamVoiceHeadsetPresent,0)==0);
    assert(call(__imp__XamVoiceHeadsetPresent,0x1234)==0);
    assert(call(__imp__XamVoiceClose,0)==0);
    assert(call(__imp__XamVoiceClose,0x1234)==0x80070006);
    for(U channel:{0u,1u}){
        assert(call(__imp__XamVoiceSubmitPacket,0,channel,buffer)==disconnected);
        assert(ctx.r3.s32<0 && std::all_of(settings,settings+256,[](uint8_t x){return x==0xef;}));
    }
    for(auto* request:{__imp__MicDeviceRequest,__imp__RmcDeviceRequest}){
        write(phys,3);write(phys+4,0xffffffff);write(phys+8,0xaabbccdd);
        assert(call(request,alias)==0xc000009d && read(phys)==3);
        assert(!read(phys+4) && read(phys+8)==0xaabbccdd);
        write(phys,0x00010003);write(phys+4,0xdeadbeef);
        assert(call(request,phys)==0xc000009d && read(phys+4)==0xdeadbeef);
        assert(call(request,page+4092)==0xc000000d);
        assert(call(request,table-4)==0xc000000d && read(table)==0xaaaa5555);
    }
    UnbindProfile();
    assert(call(__imp__XamUserGetDeviceContext,0,4,out)==invalid);
    assert(BindProfile(arena));
    UnbindProfile();
    std::puts("PASS signed-out XAM profiles, settings, voice denial, disconnected microphones and alias bounds");
}
