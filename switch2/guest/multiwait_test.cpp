// SPDX-License-Identifier: GPL-2.0-only
// Link events.cpp and ../guestmem/arena.cpp with the ReXGlue headers.
#include "events.h"
#include "worker_hooks.h"
#include <rex/ppc/context.h>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <stdexcept>

namespace band3::nx2 {
REX_EXTERN(__imp__NtCreateEvent);
REX_EXTERN(__imp__NtSetEvent);
REX_EXTERN(__imp__NtClearEvent);
REX_EXTERN(__imp__NtCreateSemaphore);
REX_EXTERN(__imp__NtReleaseSemaphore);
REX_EXTERN(__imp__NtWaitForMultipleObjectsEx);
REX_EXTERN(__imp__NtWaitForSingleObjectEx);

namespace {
using U=uint32_t;
using T=uint64_t;
constexpr U page=0xc0002000,entries=page+8,poll=page+32,interval=page+40;
constexpr U timeout=0x102,invalid=0xc000000d,badHandle=0xc0000008,unsupported=0xc00000bb;
guestmem::Arena arena;
U manual,automatic,sem;
U call(PPCFunc* fn,U a,U b=0,U c=0,U d=0,U e=0,U f=0){
    PPCContext ctx{};
    ctx.r13.u64=0x70001000;
    ctx.r3.u64=a;ctx.r4.u64=b;ctx.r5.u64=c;
    ctx.r6.u64=d;ctx.r7.u64=e;ctx.r8.u64=f;
    fn(ctx,arena.Base());
    return ctx.r3.u32;
}
U output(){
    const auto* p=arena.Translate(page,4);
    return U(p[0])<<24|U(p[1])<<16|U(p[2])<<8|U(p[3]);
}
void put(U address,T v,U bytes=4){
    auto* p=arena.Translate(address,bytes);
    assert(p);
    while(bytes){p[--bytes]=v&0xff;v>>=8;}
}
U wait(U type,U time=poll){
    return call(__imp__NtWaitForMultipleObjectsEx,3,entries,type,1,0,time);
}
U check(U handle){
    return call(__imp__NtWaitForSingleObjectEx,handle,1,0,poll);
}
void run(){
    assert(arena.Reserve() && arena.Commit(page,4096));
    assert(BindEvents(arena));
    assert(call(__imp__NtCreateEvent,page,0,0,0)==0);
    manual=output();
    assert(call(__imp__NtCreateEvent,page,0,1,0)==0);
    automatic=output();
    assert(call(__imp__NtCreateSemaphore,page,0,1,3)==0);
    sem=output();
    put(entries,automatic);put(entries+4,sem);put(entries+8,manual);
    assert(call(__imp__NtReleaseSemaphore,sem,3)==0xc000012b);
    assert(call(__imp__NtWaitForMultipleObjectsEx,0,entries,1,1,0,poll)==invalid);
    assert(call(__imp__NtWaitForMultipleObjectsEx,65,entries,1,1,0,poll)==invalid);
    assert(call(__imp__NtWaitForMultipleObjectsEx,3,page+4092,1,1,0,poll)==invalid);
    assert(call(__imp__NtWaitForMultipleObjectsEx,3,entries,1,1,1,poll)==unsupported);
    assert(wait(2)==invalid && wait(1,page+4092)==invalid);
    put(entries+8,automatic);
    assert(wait(1)==invalid); // malformed groups never consume earlier members
    put(entries+8,0xdeadbeef);
    assert(wait(1)==invalid);
    put(entries+8,manual);
    assert(wait(0)==timeout);
    assert(call(__imp__NtSetEvent,automatic)==0 && wait(0)==timeout);
    assert(wait(1)==0 && wait(1)==1 && wait(1)==timeout);
    assert(call(__imp__NtSetEvent,manual)==0 && wait(1)==2 && wait(1)==2);
    assert(call(__imp__NtReleaseSemaphore,sem,2,page)==0 && output()==0);
    assert(call(__imp__NtSetEvent,automatic)==0);
    assert(wait(0)==0 && check(automatic)==timeout && check(sem)==0 && check(sem)==timeout);
    assert(check(manual)==0 && call(__imp__NtClearEvent,manual)==0);
    assert(wait(0,0)==unsupported);
    put(interval,T(0)-10000,8);
    auto start=std::chrono::steady_clock::now();
    assert(wait(0,interval)==timeout);
    assert(std::chrono::steady_clock::now()-start>=std::chrono::milliseconds(1));
    put(interval,1,8);
    assert(wait(1,interval)==timeout);

    // Synchronous handoff releases the table lock. The snapshot must
    // survive the guest overwriting the original handle array.
    workerHooks.waitHandle=[](U pcr,const U* state,T ns){
        assert(pcr==0x70001000 && *state==0x103 && ns>1000000000);
        put(entries+8,0);
        assert(call(__imp__NtSetEvent,manual)==0 && *state==2);
        assert(call(__imp__NtClearEvent,manual)==0 && *state==2);
    };
    assert(wait(1,0)==2 && check(manual)==timeout);
    put(entries+8,manual);
    workerHooks.waitHandle=[](U,const U* state,T){
        assert(call(__imp__NtSetEvent,manual)==0 && *state==0x103);
        assert(call(__imp__NtSetEvent,automatic)==0 && *state==0x103);
        assert(call(__imp__NtReleaseSemaphore,sem,2)==0 && *state==0);
    };
    assert(wait(0,0)==0 && check(automatic)==timeout && check(sem)==0 && check(sem)==timeout);
    assert(check(manual)==0 && call(__imp__NtClearEvent,manual)==0);
    workerHooks.waitHandle=[](U,const U* state,T){
        assert(call(__imp__NtReleaseSemaphore,sem,1)==0 && *state==0x103);
        assert(call(__imp__NtSetEvent,manual)==0 && *state==0x103);
        assert(call(__imp__NtSetEvent,automatic)==0 && *state==0);
    };
    assert(wait(0,0)==0 && check(sem)==timeout && check(automatic)==timeout);
    assert(call(__imp__NtClearEvent,manual)==0);
    workerHooks.waitHandle=[](U,const U*,T){throw std::runtime_error("cancel");};
    bool cancelled=false;
    try{wait(1,0);}catch(const std::runtime_error&){cancelled=true;}
    assert(cancelled && call(__imp__NtSetEvent,automatic)==0 && check(automatic)==0);
    workerHooks.waitHandle=[](U,const U* state,T){
        assert(CloseEventHandle(sem) && *state==badHandle);
    };
    assert(wait(0,0)==badHandle);
    workerHooks.waitHandle=nullptr;
    assert(CloseEventHandle(manual) && CloseEventHandle(automatic) && UnbindEvents());
    std::puts("PASS NtWaitForMultipleObjectsEx, group handoff, mixed semaphores, timeouts, snapshot and close");
}
} // namespace
} // namespace band3::nx2
int main(){band3::nx2::run();}
