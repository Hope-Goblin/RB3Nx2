// SPDX-License-Identifier: BSD-3-Clause
// XAM ABI, key fields and startup notifications follow ReXGlue 0.10.1
// xam_notify.cpp, xnotifylistener.cpp, xnotifylistener.h and kernel_state.cpp.
// Copyright 2013-2022 Ben Vanik and Xenia contributors. Modified by Tom Clay,
// 2026. See ../vendor/rexglue/LICENSE.
#include "notify.h"
#include "events.h"
#include "save_data.h"
#include "../image/metadata.h"
#include "../image/xex.h"
#include "../startup_log.h"
#include <rex/ppc/context.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <map>
#include <mutex>
#include <new>
#if defined(__SWITCH2__)
#include <switch.h>
#endif

namespace band3::nx2 {
namespace {
using U=std::uint32_t;
using B=std::uint8_t;
using T=std::uint64_t;
#ifdef __SWITCH2__
struct Gate {
    Mutex mutex;
    Gate(){mutexInit(&mutex);}
    void lock(){mutexLock(&mutex);}
    void unlock(){mutexUnlock(&mutex);}
} gate;
#else
std::mutex gate;
#endif
struct Entry {U id,value;};
// Keep duplicate changes. Only the first listener subscribed to the system
// area receives the SDK startup sequence. Sign-in data is a changed-slot
// mask and does not indicate online connectivity.
constexpr std::array<Entry,8> startup{{
    {9,1},{9,0},           // system UI opened, closed
    {10,1},{10,1},         // user slot 0 changed
    {18,0},{18,0},         // input devices changed
    {19,0},{19,0}          // input device configuration changed
}};
struct Listener {
    T mask;
    U version;
    // Size the queue once at creation to avoid allocation in the input loop.
    std::array<Entry,256> queue;
    size_t count{};
    Listener(T areas,U latest):mask(areas),version(std::min(latest,10u)){}
    bool accepts(U id) const {
        const U area=(id>>25)&63,required=(id>>16)&511;
        return ((mask>>area)&1) && required<=version;
    }
};
guestmem::Arena* memory=nullptr;
std::map<U,Listener> listeners;
bool startupSent=false;
U position=0;

bool ready(B* base){return base && memory && memory->Base()==base;}
B* output(U address){
    if(!address || (address&3))return nullptr;
    // Guard the dispatch table and immutable title/loader pages even when
    // the caller supplies a mirrored address.
    constexpr auto afterTable=image::kImageBase+image::kImageSize+2ull*(image::kCodeSize+65536ull);
    const auto offset=guestmem::Offset(address);
    if((offset>=image::kGuestHeader && offset<image::kModuleVariable+guestmem::Arena::kPage) ||
       (offset>=image::kImageBase && offset<image::kImageBase+0xc60000) ||
       (offset>=image::kImageBase+0xe60000 && offset<afterTable))return nullptr;
    return memory->Translate(address,4);
}
void store(B* p,U data){
    if constexpr(std::endian::native==std::endian::little)data=std::byteswap(data);
    std::memcpy(p,&data,4);
}
U create(B* base,T mask,U version){
    std::lock_guard lock(gate);
    if(!ready(base))return 0;
    const bool seed=!startupSent && (mask&1);
    const U handle=CreateManualEvent(*memory,seed);
    if(!handle)return 0;
    try{
        auto [it,added]=listeners.try_emplace(handle,mask,version);
        if(!added){CloseEventHandle(handle);return 0;}
        if(seed){
            auto& list=it->second;
            std::copy(startup.begin(),startup.end(),list.queue.begin());
            list.count=startup.size();
            startupSent=true;
        }
    }catch(const std::bad_alloc&){
        CloseEventHandle(handle);
        return 0;
    }
    if(seed){
        try{startupLog.note("XAM system notification listener ready");}catch(...){}
    }
    return handle;
}
U getNext(B* base,U handle,U match,U idPtr,U dataPtr){
    std::lock_guard lock(gate);
    if(!ready(base))return 0;
    auto* id=output(idPtr);
    auto* data=output(dataPtr);
    if((idPtr && !id) || (dataPtr && !data) || (data && id==data))return 0;
    if(data)store(data,0);
    if(!id)return 0;
    store(id,0);
    auto it=listeners.find(handle);
    if(it==listeners.end())return 0;
    auto& list=it->second;
    auto begin=list.queue.begin(),end=begin+list.count;
    auto at=match?std::find_if(begin,end,[=](Entry x){return x.id==match;}):begin;
    if(at==end)return 0;
    // The event remains signaled until the last notification is removed.
    // The listener lock serializes this reset with incoming broadcasts.
    if(list.count==1 && !SetReadEvent(*memory,handle,false))return 0;
    store(id,at->id);
    if(data)store(data,at->value);
    std::move(at+1,end,at);
    --list.count;
    return 1;
}
} // namespace

bool BindNotify(guestmem::Arena& arena){
    std::lock_guard lock(gate);
    if(memory || !arena.Base())return false;
    memory=&arena;
    startupSent=false;
    position=0;
    return true;
}
void UnbindNotify(){
    std::lock_guard lock(gate);
    for(const auto& pair:listeners)CloseEventHandle(pair.first);
    listeners.clear();
    memory=nullptr;
    position=0;
}
bool CloseNotifyHandle(U handle){
    std::lock_guard lock(gate);
    if(!listeners.erase(handle))return false;
    return CloseEventHandle(handle);
}
bool BroadcastNotify(U id,U value){
    std::lock_guard lock(gate);
    if(!memory || !id)return false;
    bool delivered=true;
    for(auto& [handle,list]:listeners){
        if(!list.accepts(id))continue;
        if(list.count==list.queue.size() || (!list.count && !SetReadEvent(*memory,handle,true))){
            delivered=false;
            continue;
        }
        list.queue[list.count++]={id,value};
    }
    return delivered;
}
U NotifyPosition(){
    std::lock_guard lock(gate);
    return position;
}
REX_EXTERN(__imp__XamNotifyCreateListener){
    ctx.r3.u64=create(base,ctx.r3.u64,ctx.r4.u32);
}
REX_EXTERN(__imp__XamShowSigninUI){
    // No platform account picker on NX2. Follow the offline notification
    // sequence from ReXGlue xam_user.cpp. With local storage each attached
    // controller gets its own local profile here. Without it slot 0 is
    // re-queried and stays signed out. Never enqueue a refresh without its
    // UI-closed event.
    std::lock_guard lock(gate);
    if(!ready(base)){ctx.r3.u64=87;return;}
    ctx.r3.u64=0;
    const U pads=saves::SignIn(saves::connectedPads?saves::connectedPads():1u);
    if(pads){try{startupLog.note("Signed in local profiles on pads "+std::to_string(pads));}catch(...){}}
    const U changed=saves::Ready()?saves::SignedIn():1u;
    for(auto& [handle,list]:listeners){
        if(!list.accepts(9))continue;
        if(list.count>list.queue.size()-2 || (!list.count && !SetReadEvent(*memory,handle,true))){
            ctx.r3.u64=8;
            continue;
        }
        list.queue[list.count++]={10,changed};
        list.queue[list.count++]={9,0};
    }
}
REX_EXTERN(__imp__XNotifyGetNext){
    ctx.r3.u64=getNext(base,ctx.r3.u32,ctx.r4.u32,ctx.r5.u32,ctx.r6.u32);
}
REX_EXTERN(__imp__XNotifyPositionUI){
    // Void API. Preserve the requested placement for a future host overlay.
    std::lock_guard lock(gate);
    if(ready(base))position=ctx.r3.u32;
}
} // namespace band3::nx2
