// SPDX-License-Identifier: BSD-3-Clause
// Guest ABI adapted from ReXGlue 0.10.1 xam_user.cpp, xam_input.cpp,
// xam_voice.cpp and user_profile.h. Copyright 2020-2022 Ben Vanik and Xenia contributors.
// Modified by Tom Clay, 2026. See ../vendor/rexglue/LICENSE.
#include "profile.h"
#include "save_data.h"
#include "content.h"
#include "../image/metadata.h"
#include "../image/xex.h"
#include <rex/ppc/context.h>
#include <rex/system/xtypes.h>
#include <algorithm>
#include <bit>
#include <cstring>
#include <optional>
#include <string>

namespace band3::nx2 {
namespace {
using rex::X_HRESULT;
using rex::X_RESULT;
using rex::X_STATUS;
using U=uint32_t;
using B=uint8_t;
constexpr U slots=4, any_slot=0xff;
guestmem::Arena* session=nullptr;

// All title-facing pointers are guest addresses, including the folded aliases.
// Never let a profile buffer cover the host dispatch table or executable code.
B* buffer(B* base,U addr,U length,bool writable){
    if(!session || !base || session->Base()!=base || (addr&3))return nullptr;
    auto* p=session->Translate(addr,length);
    if(!p)return nullptr;
    const auto offset=guestmem::Offset(addr);
    const auto overlaps=[&](size_t a,size_t b){return offset<b && offset+length>a;};
    constexpr auto table=image::kImageBase+image::kImageSize;
    constexpr auto end=table+(image::kCodeSize+65536ull)/4*sizeof(PPCFunc*);
    if(overlaps(table,end))return nullptr;
    if(writable && (overlaps(image::kGuestHeader,image::kModuleVariable+guestmem::Arena::kPage) ||
                    overlaps(image::kImageBase,image::kImageBase+0xc60000) ||
                    overlaps(image::kImageBase+0xe60000,table)))return nullptr;
    return p;
}
U read32(const B* p){
    U n;
    std::memcpy(&n,p,4);
    return std::byteswap(n);
}
void write32(B* p,U n){
    const U swapped=std::byteswap(n);
    std::memcpy(p,&swapped,4);
}

U disconnectedMic(B* base,U address){
    // XMicGetStatus and XMicGetDeviceStatus pass a 16-bit operation and
    // device number. Operation zero receives a 32-bit status in the next
    // word. The title reads that word even when the request failed.
    auto* packet=buffer(base,address,8,true);
    if(!packet)return X_STATUS_INVALID_PARAMETER;
    if(!packet[0] && !packet[1])write32(packet+4,0);
    // STATUS_DEVICE_NOT_CONNECTED maps to 1167 in time_imports_status.inc.
    // Transfer and completion packets stay untouched. There is no queued I/O.
    return 0xc000009d;
}

// The ninth argument of a guest call is the word at r1+0x54.
U overlapped(const PPCContext& ctx,B* base){
    if(ctx.r1.u32>UINT32_MAX-0x58)return 0;
    const auto* p=buffer(base,ctx.r1.u32+0x54,4,false);
    return p?read32(p):0;
}
void write64(B* p,uint64_t n){write32(p,U(n>>32));write32(p+4,U(n));}
void copyName(B* out,U size,const std::string& name){
    std::memset(out,0,size);
    std::memcpy(out,name.data(),std::min<size_t>(name.size(),size-1));
}
B* bytes(B* base,U addr,U length){
    // Names may start at any byte. Check the aligned words around them.
    const U start=addr&~3u;
    auto* p=buffer(base,start,((addr+length+3)&~3u)-start,true);
    return p?p+(addr-start):nullptr;
}
// Dashboard defaults from the SDK's profile. RB3 reads vibration, zone and
// similar options and never writes them. Unknown keys return as unset.
std::optional<U> answerSettings(const PPCContext& ctx,B* base,const B* keys,B* out,U needed){
    const U count=ctx.r7.u32;
    U pad=ctx.r4.u32;
    uint64_t asked=0;
    if(ctx.r5.u32){
        const auto* list=buffer(base,ctx.r6.u32,8,false);
        asked=uint64_t(read32(list))<<32|read32(list+4);
        for(pad=0;pad<slots;++pad)if(const auto p=saves::OnPad(pad);p && p->xuid==asked)break;
    }
    if(!saves::OnPad(pad))return std::nullopt;
    std::memset(out,0,needed);
    write32(out,count);
    write32(out+4,ctx.r10.u32+8);
    for(U i=0;i<count;++i){
        const U key=read32(keys+4*i),type=key>>28;
        auto* item=out+8+40*i;
        // from, pad, owner (8), key, pad, type, pad, value (8)
        if(asked)write64(item+8,asked);
        else write32(item+8,pad);
        write32(item+16,key);
        if(type!=1 && type!=5)continue;
        U value=0;
        switch(key){
            case 0x10040003:value=3;break;           // vibration
            case 0x10040006:value=0xfa;break;        // gamerscore
            case 0x1004000E:value=0x64;break;        // voice volume
            case 0x10040012:case 0x10040022:value=1;break;
            case 0x1004001D:value=0xffff0000;break;
            case 0x1004001E:value=0xff00ff00;break;
            default:break;
        }
        write32(item,1);
        item[24]=B(type);
        write32(item+32,value);
    }
    if(const U ov=overlapped(ctx,base)){
        if(!CompleteOverlapped(base,ov,0,0,0))return X_ERROR_INVALID_PARAMETER;
        return 997;
    }
    return X_ERROR_SUCCESS;
}

// The voice setup queries the exact allocation size with index 0xff before
// looking up any user. ReXGlue computes this from the requested setting keys.
U readSettings(const PPCContext& ctx,B* base){
    const U user=ctx.r4.u32,xuids=ctx.r5.u32,list=ctx.r6.u32;
    const U count=ctx.r7.u32,ids=ctx.r8.u32,size=ctx.r9.u32,out=ctx.r10.u32;
    if(xuids>1 || (xuids?!buffer(base,list,8,false):list!=0) ||
       (!xuids && user>=slots && user!=any_slot) || !count || count>32)
        return X_ERROR_INVALID_PARAMETER;
    const auto* keys=buffer(base,ids,count*4,false);
    auto* size_ptr=buffer(base,size,4,true);
    if(!keys || !size_ptr)return X_ERROR_INVALID_PARAMETER;
    const U available=read32(size_ptr);
    if(available && !out)return X_ERROR_INVALID_PARAMETER;
    // X_USER_READ_PROFILE_SETTINGS followed by X_USER_PROFILE_SETTING entries.
    U needed=8+40*count;
    for(U i=0;i<count;i++){
        const U key=read32(keys+4*i),type=key>>28;
        if(type==4 || type==6)needed+=(key>>16)&0xfff; // WSTRING or BINARY
    }
    if(available<needed){
        if(!available)write32(size_ptr,needed);
        return X_ERROR_INSUFFICIENT_BUFFER;
    }
    auto* result=buffer(base,out,needed,true);
    if(!result)return X_ERROR_INVALID_PARAMETER;
    if(const auto done=answerSettings(ctx,base,keys,result,needed))return *done;
    // No account exists to provide data. Fail synchronously even when the
    // caller supplied an overlapped request. Nothing was queued or signaled.
    return X_ERROR_NO_SUCH_USER;
}
} // namespace

bool BindProfile(guestmem::Arena& arena){
    if(session || !arena.Base())return false;
    session=&arena;
    return true;
}
void UnbindProfile(){session=nullptr;}

REX_EXTERN(__imp__XamUserGetSigninState){
    // XUSER_SIGNIN_STATE_NOT_SIGNED_IN also represents an invalid slot.
    // A local profile is signed in, never signed in to Live.
    ctx.r3.u64=saves::OnPad(ctx.r3.u32)?1:0;
}
REX_EXTERN(__imp__XamUserGetSigninInfo){
    auto* info=buffer(base,ctx.r5.u32,40,true);
    if(info)std::memset(info,0,40);
    if(const auto profile=info?saves::OnPad(ctx.r3.u32):std::nullopt){
        // xuid, flags, state, guest number, sponsor, name[16]
        write64(info,profile->xuid);
        write32(info+12,1);
        copyName(info+24,16,profile->name);
        ctx.r3.u64=0;
        return;
    }
    // These three HRESULT imports return signed i32 values in the PPC ABI.
    ctx.r3.s64=std::bit_cast<int32_t>(info?X_E_NO_SUCH_USER:X_E_INVALIDARG);
}
REX_EXTERN(__imp__XamUserGetXUID){
    const U index=ctx.r3.u32,mask=ctx.r4.u32;
    auto* xuid=buffer(base,ctx.r5.u32,8,true);
    if(xuid)std::memset(xuid,0,8);
    const auto profile=saves::OnPad(index);
    const bool valid=mask==1 || mask==2 || mask==3 || mask==4 || mask==7;
    // Mask bit 0 asks for the offline XUID. Bits 1 and 2 ask for an online
    // one. As in the SDK a local profile answers all of them.
    if(xuid && valid && profile){
        write64(xuid,profile->xuid);
        ctx.r3.u64=0;
        return;
    }
    ctx.r3.s64=std::bit_cast<int32_t>(xuid && index<slots && valid?X_E_NO_SUCH_USER:X_E_INVALIDARG);
}
REX_EXTERN(__imp__XamUserGetName){
    if(const auto profile=saves::OnPad(ctx.r3.u32)){
        const U size=std::min(ctx.r5.u32,16u);
        auto* out=size?bytes(base,ctx.r4.u32,size):nullptr;
        if(out)copyName(out,size,profile->name);
        ctx.r3.s64=std::bit_cast<int32_t>(out?X_E_SUCCESS:X_E_INVALIDARG);
        return;
    }
    // The user lookup fails before the buffer is touched.
    ctx.r3.u64=ctx.r3.u32<slots?X_E_NO_SUCH_USER:X_E_INVALIDARG;
}
REX_EXTERN(__imp__XamUserGetDeviceContext){
    // LocalTalkerDeviceType and XMicGetDeviceType ask for a voice accessory.
    // A game controller alone does not provide a microphone or a headset.
    auto* out=buffer(base,ctx.r5.u32,4,true);
    if(out)write32(out,0);
    ctx.r3.s64=std::bit_cast<int32_t>(out?X_E_DEVICE_NOT_CONNECTED:X_E_INVALIDARG);
}
REX_EXTERN(__imp__XamUserCheckPrivilege){
    const U index=ctx.r3.u32;
    auto* out=buffer(base,ctx.r5.u32,4,true);
    if(!out || (index>=slots && index!=any_slot)){
        ctx.r3.u64=X_ERROR_INVALID_PARAMETER;
        return;
    }
    write32(out,0);
    // Aggregate queries are valid. No slot can grant a privilege.
    ctx.r3.u64=index==any_slot || saves::OnPad(index)?X_ERROR_SUCCESS:X_ERROR_NO_SUCH_USER;
}
REX_EXTERN(__imp__XamUserAreUsersFriends){
    const U index=ctx.r3.u32;
    const bool async=ctx.r7.u32!=0;
    auto* out=buffer(base,ctx.r6.u32,4,true);
    if(async?ctx.r6.u32!=0:!out){
        ctx.r3.u64=X_ERROR_INVALID_PARAMETER;
        return;
    }
    if(out)write32(out,0);
    ctx.r3.u64=index<slots?X_ERROR_NO_SUCH_USER:X_ERROR_INVALID_PARAMETER;
}
REX_EXTERN(__imp__XamUserReadProfileSettings){
    ctx.r3.u64=readSettings(ctx,base);
}
REX_EXTERN(__imp__XamVoiceCreate){
    auto* handle=buffer(base,ctx.r5.u32,4,true);
    if(handle)write32(handle,0);
    // LocalTalkerRegister uses a signed failure check. Encode the SDK's
    // access-denied result as an HRESULT, or it would register a null handle.
    ctx.r3.u64=handle && ctx.r3.u32<slots?X_HRESULT_FROM_WIN32(X_ERROR_ACCESS_DENIED):
                                         X_E_INVALIDARG;
}
REX_EXTERN(__imp__XamVoiceClose){
    // No handles are issued. A null close is harmless during teardown.
    ctx.r3.u64=ctx.r3.u32?X_HRESULT_FROM_WIN32(X_ERROR_INVALID_HANDLE):X_E_SUCCESS;
}
REX_EXTERN(__imp__XamVoiceHeadsetPresent){
    ctx.r3.u64=0;
}
REX_EXTERN(__imp__XamVoiceSubmitPacket){
    // Both submit directions check for a negative result before consuming
    // any data. Do not touch the audio packet or mark it as submitted.
    ctx.r3.u64=X_E_DEVICE_NOT_CONNECTED;
}
REX_EXTERN(__imp__MicDeviceRequest){
    ctx.r3.u64=disconnectedMic(base,ctx.r3.u32);
}
REX_EXTERN(__imp__RmcDeviceRequest){
    ctx.r3.u64=disconnectedMic(base,ctx.r3.u32);
}
// The title only asks for these once a player is signed in. Each needs an
// answer, because a missing service stops the game.
REX_EXTERN(__imp__XamReadTileToTexture){
    // image type, title, tile (64 bits), user, pixels, stride, height,
    // overlapped. RB3 asks for a 64 by 64 linear ARGB player picture.
    const U stride=ctx.r8.u32,height=ctx.r9.u32;
    auto* out=stride>=4 && stride<=4096 && !(stride&3) && height && height<=256?
        buffer(base,ctx.r7.u32,stride*height,true):nullptr;
    if(!out){ctx.r3.u64=X_ERROR_INVALID_PARAMETER;return;}
    constexpr U tint[4]{0xff2f9e4f,0xffc23b3b,0xffc9a227,0xff3a6fc4};
    const U color=tint[std::min(ctx.r6.u32,3u)];
    const float size=float(std::min(stride/4,height));
    for(U y=0;y<height;++y)for(U x=0;x<stride/4;++x){
        // A head and shoulders on the color of the player's number.
        const float u=(float(x)+.5f)/size-.5f,v=(float(y)+.5f)/size;
        const bool head=u*u+(v-.36f)*(v-.36f)<.0324f;
        const bool body=v>.6f && u*u/.1156f+(v-1.f)*(v-1.f)/.16f<1.f;
        write32(out+y*stride+4*x,head || body?0xfff2f2f2:color);
    }
    const U ov=ctx.r10.u32;
    ctx.r3.u64=ov?CompleteOverlapped(base,ov,0,0,0)?997:X_ERROR_INVALID_PARAMETER:X_ERROR_SUCCESS;
}
REX_EXTERN(__imp__XamWriteGamerTile){
    // Awarded pictures belong to a console account. Accept and drop them so
    // the title clears its pending reward.
    const U ov=ctx.r8.u32;
    ctx.r3.u64=ov?CompleteOverlapped(base,ov,0,0,0)?997:X_ERROR_INVALID_PARAMETER:X_ERROR_SUCCESS;
}
REX_EXTERN(__imp__XamShowKeyboardUI){
    // user, flags, default text, title, description, buffer, characters,
    // overlapped. Confirms the suggested text, as the SDK does without a
    // window. An empty suggestion gets a usable name.
    const U length=ctx.r9.u32,ov=ctx.r10.u32;
    if(!length || length>1024 || (ctx.r8.u32&1)){ctx.r3.u64=X_ERROR_INVALID_PARAMETER;return;}
    auto* out=bytes(base,ctx.r8.u32,length*2);
    if(!out){ctx.r3.u64=X_ERROR_INVALID_PARAMETER;return;}
    std::u16string text;
    for(U i=0;ctx.r5.u32 && i<length-1 && ctx.r5.u32<=UINT32_MAX-2*i-2;++i){
        const auto* c=session->Translate(ctx.r5.u32+2*i,2);
        if(!c || !(c[0]|c[1]))break;
        text+=char16_t(c[0]<<8|c[1]);
    }
    if(text.find_first_not_of(u' ')==text.npos)text=u"Player "+std::u16string(1,char16_t(u'1'+std::min(ctx.r3.u32,3u)));
    text.resize(std::min<size_t>(text.size(),length-1));
    std::memset(out,0,length*2);
    for(size_t i=0;i<text.size();++i){out[2*i]=B(text[i]>>8);out[2*i+1]=B(text[i]);}
    ctx.r3.u64=ov?CompleteOverlapped(base,ov,0,0,0)?997:X_ERROR_INVALID_PARAMETER:X_ERROR_SUCCESS;
}
// Account, friend and store pages need the console dashboard. The title
// treats a failure as a page that did not open.
REX_EXTERN(__imp__XamShowGamerCardUIForXUID){ctx.r3.u64=X_ERROR_FUNCTION_FAILED;}
REX_EXTERN(__imp__XamShowFriendsUI){ctx.r3.u64=X_ERROR_FUNCTION_FAILED;}
REX_EXTERN(__imp__XamShowMarketplaceUI){ctx.r3.u64=X_ERROR_FUNCTION_FAILED;}
REX_EXTERN(__imp__XamShowMarketplaceDownloadItemsUI){ctx.r3.u64=X_ERROR_FUNCTION_FAILED;}
REX_EXTERN(__imp__XamUserGetMembershipTierFromXUID){ctx.r3.u64=0;}
REX_EXTERN(__imp__XamUserGetOnlineCountryFromXUID){ctx.r3.u64=0;}
} // namespace band3::nx2
