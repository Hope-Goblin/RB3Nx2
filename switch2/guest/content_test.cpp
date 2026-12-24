// SPDX-License-Identifier: GPL-2.0-only
// Standalone host test. Link with content.cpp, events.cpp and guestmem/arena.cpp.
#include "content.h"
#include "events.h"
#include <rex/ppc/context.h>
#include <array>
#include <bit>
#include <cassert>
#include <cstdio>
#include <cstring>

namespace band3::nx2 {
REX_EXTERN(__imp__XamContentCreateEnumerator);
REX_EXTERN(__imp__XamBackgroundDownloadSetMode);
REX_EXTERN(__imp__XamCreateEnumeratorHandle);
REX_EXTERN(__imp__XamEnumerate);
REX_EXTERN(__imp__XamGetOverlappedResult);
REX_EXTERN(__imp__XamContentClose);
REX_EXTERN(__imp__XamShowDeviceSelectorUI);
REX_EXTERN(__imp__XamContentGetDeviceState);
REX_EXTERN(__imp__XamContentGetDeviceData);
REX_EXTERN(__imp__NtWaitForSingleObjectEx);
}

int main(){
    using namespace band3::nx2;
    using U=uint32_t;
    constexpr U data=0xc0020000,mirror=0xa0020000,ov=data+0x180,bytes=data+0x200,
                handle=bytes+4,count=handle+4,timeout=count+4,record=308;
    guestmem::Arena arena;
    assert(!BindContent(arena));
    assert(arena.Reserve() && arena.Commit(data,4096));
    assert(BindEvents(arena) && BindContent(arena) && !BindContent(arena));
    auto put=[&](U address,U value){
        value=std::byteswap(value);
        std::memcpy(arena.Translate(address,4),&value,4);
    };
    auto get=[&](U address){
        U value;std::memcpy(&value,arena.Translate(address,4),4);
        return std::byteswap(value);
    };
    auto invoke=[&](PPCFunc* fn,U a,U b=0,U c=0,U d=0,U e=0,U f=0,U g=0){
        PPCContext ctx{};
        ctx.r3.u64=a;ctx.r4.u64=b;ctx.r5.u64=c;ctx.r6.u64=d;
        ctx.r7.u64=e;ctx.r8.u64=f;ctx.r9.u64=g;
        fn(ctx,arena.Base());return ctx.r3.u32;
    };
    auto open=[&](U n,U device=0,U h=handle){
        return invoke(__imp__XamContentCreateEnumerator,0xfe,device,1,0,n,bytes,h);
    };
    auto poll=[&](U h){return invoke(__imp__NtWaitForSingleObjectEx,h,1,0,timeout);};
    put(data,0x12345678);
    put(count,0xffffffff);
    for(auto mode:{1u,2u,2u,1u})
        assert(invoke(__imp__XamBackgroundDownloadSetMode,mode)==0);
    assert(invoke(__imp__XamBackgroundDownloadSetMode,9)==87);
    PPCContext custom{};
    custom.r10.u64=count;
    __imp__XamCreateEnumeratorHandle(custom,arena.Base());
    assert(custom.r3.u32==87 && get(count)==0xffffffff);
    assert(invoke(__imp__XamShowDeviceSelectorUI,0xff,1,0,0x44000,count,ov)==997);
    assert(!get(count) && get(ov)==1223 && get(ov+24)==0x800704c7);
    assert(invoke(__imp__XamShowDeviceSelectorUI,0xff,1,0,0x44000,ov,ov)==87);
    assert(invoke(__imp__XamContentGetDeviceState,1)==1167);
    assert(invoke(__imp__XamContentGetDeviceData,1,data)==1167);
    assert(get(data)==0x12345678);
    put(count,0xffffffff);
    assert(open(0)==0x80070057 && !get(bytes));
    assert(open(UINT32_MAX)==0x80070057 && !get(bytes));
    assert(open(1,7)==0x80070057 && !get(bytes));
    assert(open(1,0,bytes)==0x80070057 && !get(bytes));
    assert(open(1,0,data+4096)==0x80070057 && !get(bytes));
    assert(!open(1) && get(bytes)==record);
    const U a=get(handle);
    assert(a && poll(a)==0x102);
    assert(!invoke(__imp__XamContentCreateEnumerator,0xff,0,2,0,2,bytes,handle));
    const U b=get(handle);
    assert(a!=b && get(bytes)==2*record);
    // CacheMgrXbox issues this exact overlapped read without a completion event.
    assert(invoke(__imp__XamEnumerate,a,0,mirror,record,0,ov)==997);
    assert(get(ov)==18 && !get(ov+4) && get(ov+24)==0x80070012);
    assert(invoke(__imp__XamGetOverlappedResult,ov,count,0)==18 && !get(count));
    assert(!poll(a) && poll(b)==0x102 && get(data)==0x12345678);
    assert(invoke(__imp__XamEnumerate,b,0,data,record,count)==122);
    assert(invoke(__imp__XamEnumerate,b,0,data+4096,2*record,count)==87);
    assert(invoke(__imp__XamEnumerate,b,0,data,2*record,count)==18 && !get(count));
    assert(invoke(__imp__XamEnumerate,b,0,data,2*record,count)==18);
    const U event=CreateManualEvent(arena,false);
    put(ov,997);put(ov+12,event);
    assert(invoke(__imp__XamGetOverlappedResult,ov,count,0)==996);
    assert(poll(event)==0x102);
    assert(invoke(__imp__XamEnumerate,b,0,data,2*record,0,ov)==997);
    assert(!poll(event) && get(ov)==18 && get(data)==0x12345678);
    assert(CloseEventHandle(event));
    assert(invoke(__imp__XamEnumerate,b,0,data,2*record,0,ov)==6);
    assert(invoke(__imp__XamContentClose,data)==2);
    assert(CloseContentHandle(a) && !CloseContentHandle(a));
    assert(invoke(__imp__XamEnumerate,a,0,data,record,count)==6);
    assert(!CloseContentHandle(0));
    UnbindContent();
    assert(invoke(__imp__XamBackgroundDownloadSetMode,2)==87);
    assert(poll(b)==0xc0000008);
    assert(BindContent(arena) && !open(1));
    UnbindContent();
    assert(UnbindEvents());
    std::puts("PASS empty Xbox content searches, folded buffers, events, completion and teardown");
}
