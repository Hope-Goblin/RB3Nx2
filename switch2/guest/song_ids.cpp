// SPDX-License-Identifier: GPL-2.0-only
// Offline counterpart of FileSongIdAs in src/Hooks/song_id.cpp. The song
// manager's index key must agree with the ID inside the metadata object,
// including when the original archive's corrections supplied another ID.
#include "song_ids.h"
#include "../guestmem/exports.h"
#include "../image/metadata.h"
#include "../image/xex.h"
#include "../startup_log.h"
#include <rex/ppc/context.h>
#include <bit>
#include <cstring>
#include <stdexcept>

namespace band3::nx2 {
namespace {
using U=std::uint32_t;
using Byte=std::uint8_t;
constexpr U idOffset=0x30,frameOffset=84;
struct Session {
    Byte* base{};
    U filed{},cached{},corrected{};
};
// Guest workers have exclusive access while running. No pointers into a
// song object or its stack frame survive a single hook invocation.
Session session;

Byte* record(U address,U offset){
    auto* p=guestmem::ServiceBytes(session.base,address,offset+sizeof(U));
    if(!p || (address&3))throw std::runtime_error("Invalid song ID record");
    const auto pos=guestmem::Offset(address)+offset;
    if((pos>=image::kImageBase && pos<image::kImageBase+image::kImageSize) ||
       (pos>=image::kGuestHeader && pos<image::kModuleVariable+guestmem::Arena::kPage))
        throw std::runtime_error("Song ID outside writable title memory");
    return p+offset;
}
U readId(const Byte* p){
    U n;
    std::memcpy(&n,p,sizeof n);
    return std::byteswap(n);
}
void reconcile(U metadata,U filed,bool cache){
    if(!metadata)return;
    auto* id=record(metadata,idOffset);
    if(readId(id)!=filed){
        U be=std::byteswap(filed);
        std::memcpy(id,&be,sizeof be);
        ++session.corrected;
    }
    if(cache)++session.cached;else ++session.filed;
    if(session.filed+session.cached==1)startupLog.note("Song manager indexed its first metadata record");
}
} // namespace

void BindSongIds(guestmem::Arena& arena){
    if(session.base || !arena.Base())throw std::runtime_error("Invalid song ID session");
    session={arena.Base()};
}
void UnbindSongIds() noexcept{
    auto ended=session;
    session={};
    if(ended.filed || ended.cached){
        try{
            startupLog.note("Song metadata records filed "+std::to_string(ended.filed)+
                ", cached "+std::to_string(ended.cached)+", IDs corrected "+std::to_string(ended.corrected));
        }catch(...){}
    }
}
} // namespace band3::nx2

void SongIdFiledHook(PPCRegister& r27,PPCRegister& r30){
    band3::nx2::reconcile(r30.u32,r27.u32,false);
}
void SongIdCachedHook(PPCRegister& r29,PPCRegister& r31){
    using namespace band3::nx2;
    if(r29.u32)reconcile(r29.u32,readId(record(r31.u32,frameOffset)),true);
}
