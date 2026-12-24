// SPDX-License-Identifier: GPL-2.0-only
// Read-only execution metadata service, following ReXGlue 0.10.1
// src/kernel/xam/xam_info.cpp and UserModule::GetOptHeader.
#include "xam.h"
#include "metadata.h"
#include "xex.h"
#include <rex/ppc/context.h>
#include <rex/system/xtypes.h>

extern "C" REX_FUNC(__imp__RtlImageXexHeaderField);

namespace band3::nx2::image {
namespace {
struct MainModule {
    guestmem::Arena* arena{};
    uint32_t execution{};
};
MainModule current{};
constexpr uint32_t kExecutionInfo=0x40006;
constexpr size_t kRecordBytes=24;

uint32_t word(const uint8_t* p) noexcept {
    return uint32_t(p[0])<<24 | uint32_t(p[1])<<16 | uint32_t(p[2])<<8 | p[3];
}
uint32_t execution_id(guestmem::Arena& arena) noexcept {
    // Use the same header resolver as title startup. The caller never
    // supplies a guest address to interpret as an arbitrary XEX header.
    PPCContext lookup{};
    lookup.r3.u64=kGuestHeader;
    lookup.r4.u64=kExecutionInfo;
    __imp__RtlImageXexHeaderField(lookup,arena.Base());
    const auto address=lookup.r3.u32;
    if(address<kGuestHeader || address>kModuleVariable-kRecordBytes || address%4)return 0;
    const auto* record=arena.Translate(address,kRecordBytes);
    if(!record || word(record+12)!=0x45410914 || word(record+4)!=0x501)return 0;
    return address;
}

bool protected_output(uint32_t address) noexcept {
    // Protect title metadata and the host function-pointer array from
    // output writes, including the alternate alias of the executable.
    const auto at=guestmem::Offset(address);
    constexpr auto slots=(kCodeSize+65536ull)/4;
    constexpr auto table=kImageBase+kImageSize;
    return (at>=kGuestHeader && at<kModuleVariable+guestmem::Arena::kPage) ||
           (at>=table && at<table+slots*sizeof(PPCFunc*)) ||
           (at>=kImageBase && at<kImageBase+0xc60000) ||
           (at>=kImageBase+0xe60000 && at<table);
}
} // namespace

bool BindXam(guestmem::Arena& arena) noexcept {
    if(current.arena || !arena.Base())return false;
    const auto address=execution_id(arena);
    if(!address)return false;
    current={&arena,address};
    return true;
}
void UnbindXam() noexcept {current={};}

// Pinned ReXGlue 0.10.1 XAM region and XConfig defaults. These are
// guest settings, independent of the host's physical location.
extern "C" REX_FUNC(__imp__XGetGameRegion){
    ctx.r3.u64=0xffff;
}
extern "C" REX_FUNC(__imp__XamGetSystemVersion){
    // ReXGlue 0.10.1 xam_info.cpp exposes the legacy API level (0).
    // No Xbox system software or firmware version is present on NX2.
    ctx.r3.u64=0;
}
extern "C" REX_FUNC(__imp__ExGetXConfigSetting){
    using rex::X_STATUS;
    using U=uint32_t;
    const auto category=uint16_t(ctx.r3.u32),id=uint16_t(ctx.r4.u32);
    const U destination=ctx.r5.u32,required=ctx.r7.u32;
    const auto capacity=uint16_t(ctx.r6.u32);
    ctx.r3.u64=X_STATUS_ACCESS_VIOLATION;
    if(!current.arena || current.arena->Base()!=base)return;
    auto output=[](U address,U n)->uint8_t*{
        if(!address || address>UINT32_MAX-(n-1))return nullptr;
        for(U i=0;i<n;++i)if(protected_output(address+i))return nullptr;
        return current.arena->Translate(address,n);
    };
    auto* size=required?output(required,2):nullptr;
    if(required && !size)return;
    if(size)size[0]=size[1]=0;
    U n=4,value=0;
    if(category==2 && id==2)value=0x1000;
    else if(category==3){
        switch(id){
        case 1:case 2:case 3:case 4:case 5:case 6:case 7:break;
        case 9:value=1;break;
        case 10:value=0x40000;break;
        case 11:value=0x10001;break;
        case 12:value=0x40;break;
        case 14:n=1;value=103;break;
        default:ctx.r3.u64=X_STATUS_INVALID_PARAMETER_2;return;
        }
    }else{
        ctx.r3.u64=category==2?X_STATUS_INVALID_PARAMETER_2:X_STATUS_INVALID_PARAMETER_1;
        return;
    }
    if(destination){
        if(capacity<n){ctx.r3.u64=X_STATUS_BUFFER_TOO_SMALL;return;}
        auto* dst=output(destination,n);
        if(!dst)return;
        for(U i=0;i<n;++i)dst[i]=uint8_t(value>>(8*(n-1-i)));
    }else if(capacity){ctx.r3.u64=X_STATUS_INVALID_PARAMETER_3;return;}
    if(size)size[1]=uint8_t(n);
    ctx.r3.u64=X_STATUS_SUCCESS;
}

extern "C" REX_FUNC(__imp__XamGetExecutionId) {
    using rex::X_STATUS;
    const auto output=ctx.r3.u32;
    ctx.r3.u64=X_STATUS_NOT_FOUND;
    if(!base || !current.arena || current.arena->Base()!=base ||
       execution_id(*current.arena)!=current.execution)return;
    ctx.r3.u64=X_STATUS_INVALID_PARAMETER;
    if(!output || output%4)return;
    ctx.r3.u64=X_STATUS_ACCESS_VIOLATION;
    auto* p=current.arena->Translate(output,4);
    if(!p || protected_output(output))return;
    // The XAM argument is a guest pointer to a 32-bit guest pointer.
    for(unsigned i=0;i<4;++i)p[i]=uint8_t(current.execution>>(24-8*i));
    ctx.r3.u64=X_STATUS_SUCCESS;
}
} // namespace band3::nx2::image
