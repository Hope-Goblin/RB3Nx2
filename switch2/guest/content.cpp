// SPDX-License-Identifier: BSD-3-Clause
// NX2 offline implementation of the ReXGlue 0.10.1 XAM content ABI.
// Derived from xam_content.cpp, xam_enum.cpp and xam_msg.cpp.
// Copyright 2022 Ben Vanik and Xenia contributors. Modified by Tom Clay,
// 2026. See ../vendor/rexglue/LICENSE.
#include "content.h"
#include "events.h"
#include "save_data.h"
#include "../image/metadata.h"
#include "../image/xex.h"
#include "../startup_log.h"
#include <rex/ppc/context.h>
#include <array>
#include <bit>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace band3::nx2 {
REX_EXTERN(__imp__NtWaitForSingleObjectEx);
namespace {
using U=uint32_t;
using B=uint8_t;
constexpr U invalid=87,badHandle=6,noFiles=18,pending=997,incomplete=996;
constexpr U invalidArg=0x80070057,recordBytes=0x134;
constexpr U overlappedBytes=0x1c;
guestmem::Arena* memory=nullptr;
struct Enumeration {U handle{},bytes{};std::vector<saves::Record> items;};
std::array<Enumeration,64> enumerators{};
bool logged=false,loggedStorage=false,loggedDevice=false;

B* span(B* base,U address,U bytes,bool writing=true){
    if(!memory || memory->Base()!=base || !address || !bytes)return nullptr;
    const auto offset=guestmem::Offset(address);
    auto overlaps=[&](size_t lo,size_t hi){return offset<hi && offset+bytes>lo;};
    constexpr size_t table=image::kImageBase+image::kImageSize;
    if(overlaps(table,table+2ull*(image::kCodeSize+65536)))return nullptr;
    if(writing && (overlaps(image::kGuestHeader,image::kModuleVariable+4096) ||
                   overlaps(image::kImageBase,image::kImageBase+0xc60000) ||
                   overlaps(image::kImageBase+0xe60000,table)))return nullptr;
    return memory->Translate(address,bytes);
}
U read(const B* p){U word;std::memcpy(&word,p,4);return std::byteswap(word);}
void write(B* p,U word){word=std::byteswap(word);std::memcpy(p,&word,4);}
Enumeration* find(U handle){
    for(auto& item:enumerators)if(item.handle==handle)return &item;
    return nullptr;
}

// XAM_OVERLAPPED, see rex/system/xio.h. The offline catalog requires no I/O.
// Complete before returning IO_PENDING and publish completion to the event
// only after the result, item count and extended status are all readable.
U finish(B* base,U address,U result,U extended,U length=0){
    if(!address)return result;
    auto* ov=span(base,address,overlappedBytes);
    if(!ov || (address&3))return invalid;
    if(read(ov+16))return 50; // No asynchronous callback/APC service.
    U event=read(ov+12);
    if(event && (!SetReadEvent(*memory,event,false)))return badHandle;
    write(ov+4,length);
    write(ov+24,extended);
    write(ov,result);
    if(event && !SetReadEvent(*memory,event,true))return badHandle;
    return pending;
}
U create(PPCContext& ctx,B* base){
    U user=ctx.r3.u32,device=ctx.r4.u32,items=ctx.r7.u32;
    U outSize=ctx.r8.u32,outHandle=ctx.r9.u32;
    auto* size=span(base,outSize,4);
    auto* handle=span(base,outHandle,4);
    if((outSize && !size) || ((outSize|outHandle)&3) || (size && size==handle))return invalidArg;
    if(!handle || !items || items>UINT32_MAX/recordBytes || device>2 ||
       (user>=4 && user!=0xfe && user!=0xff)){
        if(size)write(size,0);
        return invalidArg;
    }
    auto* entry=find(0);
    if(!entry)return 8;
    U h=CreateManualEvent(*memory,false);
    if(!h)return 8;
    *entry={h,items*recordBytes,device>1?std::vector<saves::Record>{}:saves::List(user,ctx.r5.u32)};
    if(size)write(size,entry->bytes);
    write(handle,h);
    if(!logged){
        logged=true;
        startupLog.note(saves::Ready()?"Opened local content catalog":"Opened offline Xbox content catalog. No mounted saves or DLC");
    }
    return 0;
}
U enumerate(PPCContext& ctx,B* base){
    U h=ctx.r3.u32,buffer=ctx.r5.u32,length=ctx.r6.u32;
    U outCount=ctx.r7.u32,ov=ctx.r8.u32;
    auto* item=find(h);
    if(!h || !item)return badHandle;
    if(ctx.r4.u32 || (outCount && ov))return invalid;
    auto* count=span(base,outCount,4);
    if(outCount && (!count || (outCount&3)))return invalid;
    // The read-only disc archives are distinct from Xbox content packages.
    // No save or marketplace containers are mounted in this build.
    // Save packages from local storage are listed when it is available.
    U result=noFiles,items=0;
    if(!buffer)result=invalid;
    else if(length<item->bytes)result=122;
    else if(auto* out=span(base,buffer,item->bytes);!out)result=invalid;
    else if(!item->items.empty()){
        items=std::min(U(item->items.size()),item->bytes/recordBytes);
        for(U i=0;i<items;++i)std::memcpy(out+i*recordBytes,item->items[i].data(),recordBytes);
        item->items.erase(item->items.begin(),item->items.begin()+items);
        result=0;
    }
    if(count)write(count,items);
    U status=finish(base,ov,result,result?0x80070000u|result:0,items);
    if(status==pending || !ov)SetReadEvent(*memory,h,true);
    return status;
}
U getResult(PPCContext& ctx,B* base){
    U address=ctx.r3.u32,outLength=ctx.r4.u32;
    auto* ov=span(base,address,overlappedBytes,false);
    auto* count=span(base,outLength,4);
    if(!ov || ((address|outLength)&3) || (outLength && !count))return invalid;
    if(read(ov)==pending){
        if(!ctx.r5.u32 || !read(ov+12))return incomplete;
        PPCContext wait=ctx;
        wait.r3.u64=read(ov+12);wait.r4.u64=1;
        wait.r5.u64=wait.r6.u64=0;
        __imp__NtWaitForSingleObjectEx(wait,base);
        if(wait.r3.u32)return wait.r3.u32==0xc0000008?badHandle:incomplete;
        ov=span(base,address,overlappedBytes,false);
        if(!ov || read(ov)==pending)return incomplete;
        if(outLength && !(count=span(base,outLength,4)))return invalid;
    }
    U result=read(ov);
    if(count && !(result&0xc0000000u))write(count,read(ov+4));
    return result;
}
bool text(B* base,U address,std::string& out){
    for(U i=0;i<260 && address<=UINT32_MAX-i;++i){
        const auto* p=span(base,address+i,1,false);
        if(!p)return false;
        if(!*p)return true;
        out+=char(*p);
    }
    return false;
}
bool record(B* base,U address,saves::Record& out){
    const auto* p=span(base,address,recordBytes,false);
    if(!p)return false;
    std::memcpy(out.data(),p,recordBytes);
    return true;
}
// XamContentCreateEx(user, root, data, flags, disposition*, license*,
// cache size, content size, overlapped). The ninth argument is on the stack.
U mount(PPCContext& ctx,B* base){
    saves::Record data;
    std::string name;
    if(!text(base,ctx.r4.u32,name) || !record(base,ctx.r5.u32,data) || ctx.r1.u32>UINT32_MAX-0x58)return invalid;
    const auto* stack=span(base,ctx.r1.u32+0x54,4,false);
    const U ov=stack?read(stack):0;
    auto* disposition=span(base,ctx.r7.u32,4);
    auto* license=span(base,ctx.r8.u32,4);
    if((ctx.r7.u32 && !disposition) || (ctx.r8.u32 && !license))return invalid;
    const auto state=saves::Mount(ctx.r3.u32,name,data,ctx.r6.u32);
    const U result=U(state.result);
    if(disposition)write(disposition,state.disposition);
    if(license && !result)write(license,0);
    char line[160];
    std::snprintf(line,sizeof line,"Save package %.40s as %.16s for user %u, flags %x, result %u",
        reinterpret_cast<const char*>(data.data()+0x108),name.c_str(),ctx.r3.u32,ctx.r6.u32,result);
    startupLog.note(line);
    return finish(base,ov,result,result?0x80070000u|result:0,state.disposition);
}
} // namespace

bool BindContent(guestmem::Arena& arena){
    if(memory || !arena.Base())return false;
    memory=&arena;
    logged=loggedStorage=loggedDevice=false;
    return true;
}
void UnbindContent(){
    for(auto& item:enumerators)if(item.handle){
        CloseEventHandle(item.handle);
        item={};
    }
    memory=nullptr;
}
bool CloseContentHandle(U handle){
    auto* item=find(handle);
    if(!item || !handle)return false;
    *item={};
    return CloseEventHandle(handle);
}
bool CompleteOverlapped(B* base,U address,U result,U extended,U length){
    return address && finish(base,address,result,extended,length)==pending;
}
REX_EXTERN(__imp__XamContentCreateEnumerator){ctx.r3.u64=create(ctx,base);}
REX_EXTERN(__imp__XamBackgroundDownloadSetMode){
    // The title changes download policy as it opens or leaves library and
    // store panels. With no online queue, both supported modes are already
    // satisfied. Never start a transfer or mark an item as downloaded.
    const U mode=ctx.r3.u32;
    ctx.r3.u64=memory && memory->Base()==base && (mode==1 || mode==2)?0:invalid;
}
// Match ReXGlue 0.10.1 xam_enum.cpp for private XAM enumerators. Offline
// services don't own a private item provider. The caller handles failure
// before querying a handle. Disc content uses the separate API above.
REX_EXTERN(__imp__XamCreateEnumeratorHandle){ctx.r3.u64=invalid;}
REX_EXTERN(__imp__XamEnumerate){ctx.r3.u64=enumerate(ctx,base);}
REX_EXTERN(__imp__XamGetOverlappedResult){ctx.r3.u64=getResult(ctx,base);}
// The SD archive mount is read-only and cannot serve as an Xbox save
// device. Complete the title's asynchronous picker as "no selection".
// CacheMgrXbox::PollChoose reads the device word after the status changes.
REX_EXTERN(__imp__XamShowDeviceSelectorUI){
    const U user=ctx.r3.u32,output=ctx.r7.u32,ov=ctx.r8.u32;
    auto* device=span(base,output,4);
    if(!device || (output&3) || (user>=4 && user!=0xff && user!=0xfe)){
        ctx.r3.u64=invalid;return;
    }
    if(ov){
        auto* status=span(base,ov,overlappedBytes);
        if(!status || (ov&3) || (device<status+overlappedBytes && status<device+4)){
            ctx.r3.u64=invalid;return;
        }
        if(read(status+16)){ctx.r3.u64=50;return;}
    }
    if(saves::Ready()){
        // One device, so there is nothing to ask. A console with only its
        // own drive also returns it without opening the picker.
        write(device,saves::device);
        ctx.r3.u64=finish(base,ov,0,0);
        if(!loggedDevice){
            loggedDevice=true;
            startupLog.note("Selected local storage for the title");
        }
        return;
    }
    write(device,0);
    ctx.r3.u64=finish(base,ov,1223,0x800704c7);
    if(!loggedStorage){
        loggedStorage=true;
        startupLog.note("No Xbox save device mounted. Returned without selecting storage");
    }
}
REX_EXTERN(__imp__XamContentGetDeviceState){
    if(saves::Ready() && ctx.r3.u32==saves::device){
        ctx.r3.u64=finish(base,ctx.r4.u32,0,0);
        return;
    }
    ctx.r3.u64=ctx.r4.u32?finish(base,ctx.r4.u32,1627,1167):1167;
}
REX_EXTERN(__imp__XamContentGetDeviceData){
    if(saves::Ready() && ctx.r3.u32==saves::device){
        // X_CONTENT_DEVICE_DATA, id, type 1 (hard drive), two sizes, name.
        auto* out=span(base,ctx.r4.u32,0x50);
        if(!out || (ctx.r4.u32&3)){ctx.r3.u64=invalid;return;}
        std::memset(out,0,0x50);
        write(out,saves::device);
        write(out+4,1);
        write(out+8,U(saves::capacityBytes>>32));write(out+12,U(saves::capacityBytes));
        write(out+16,U(saves::freeBytes>>32));write(out+20,U(saves::freeBytes));
        constexpr char name[]="SD card";
        for(unsigned i=0;name[i];++i)out[25+2*i]=B(name[i]);
        ctx.r3.u64=0;
        return;
    }
    ctx.r3.u64=ctx.r4.u32?1167:invalid;
}
REX_EXTERN(__imp__XamContentClose){
    // This API closes a named package root. NtClose handles enumerators.
    std::string name;
    if(!text(base,ctx.r3.u32,name) || name.empty()){ctx.r3.u64=invalid;return;}
    const U result=saves::Unmount(name)==saves::Result::ok?0:2;
    ctx.r3.u64=finish(base,ctx.r4.u32,result,result);
}
REX_EXTERN(__imp__XamContentCreateEx){ctx.r3.u64=mount(ctx,base);}
REX_EXTERN(__imp__XamContentDelete){
    saves::Record data;
    if(!record(base,ctx.r4.u32,data)){ctx.r3.u64=invalid;return;}
    const U result=U(saves::Delete(ctx.r3.u32,data));
    ctx.r3.u64=finish(base,ctx.r5.u32,result,result?0x80070000u|result:0);
}
REX_EXTERN(__imp__XamContentFlush){
    // Closing or flushing a file already replaced it on the card.
    std::string name;
    ctx.r3.u64=text(base,ctx.r3.u32,name)?finish(base,ctx.r4.u32,0,0):invalid;
}
REX_EXTERN(__imp__XamContentGetCreator){
    // user, data, is creator*, XUID*, overlapped. Local saves always belong
    // to the profile whose folder holds them.
    saves::Record data;
    auto* creator=span(base,ctx.r5.u32,4);
    auto* xuid=span(base,ctx.r6.u32,8);
    if(!record(base,ctx.r4.u32,data) || !creator || (ctx.r6.u32 && !xuid)){ctx.r3.u64=invalid;return;}
    const auto profile=saves::OnPad(ctx.r3.u32);
    const bool present=saves::Exists(ctx.r3.u32,data);
    write(creator,present);
    if(xuid){
        const auto id=present && profile?profile->xuid:0;
        write(xuid,U(id>>32));write(xuid+4,U(id));
    }
    const U result=present?0:3;
    ctx.r3.u64=finish(base,ctx.r7.u32,result,result?0x80070000u|result:0);
}
} // namespace band3::nx2
