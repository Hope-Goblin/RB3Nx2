// SPDX-License-Identifier: GPL-2.0-only
// Host-only. The matching driver extracts a fixed private subset of functions.
#include <rex/ppc/context.h>
#include <rex/chrono/clock.h>
#include "guestmem/exports.h"
#include "guest/heap.h"
#include "guest/sync.h"
#include "image/metadata.h"
#include "image/xex.h"
#include <bit>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string_view>

using namespace band3::nx2;
struct Boundary { const char* name; uint32_t address; };
static guestmem::Arena arena;
static unsigned entries,callDepth;
struct Frame {
    Frame() {
        if (callDepth>=128) throw Boundary{"call depth",0};
        ++callDepth;
    }
    ~Frame() { --callDepth; }
};
static uint32_t tlsSlot=UINT32_MAX,crtAllocation;
static bool tlsWritten,mtinitEntered,mtinitPassed;
static unsigned ctors;

static uint8_t* checked(uint32_t addr, size_t n) {
    auto* p = arena.Translate(addr,n);
    if (!p) throw Boundary{"unmapped",addr};
    return p;
}
template<typename T> static T readBE(uint32_t addr) {
    if constexpr(sizeof(T)==4) {
        if (addr==image::kTimeStampBundle+16)
            return std::byteswap(__atomic_load_n(reinterpret_cast<uint32_t*>(checked(addr,4)),__ATOMIC_RELAXED));
    }
    T x;
    std::memcpy(&x,checked(addr,sizeof(x)),sizeof(x));
    return std::byteswap(x);
}
template<typename T> static void writeBE(uint32_t addr,T x) {
    x=std::byteswap(x);
    std::memcpy(checked(addr,sizeof(x)),&x,sizeof(x));
}
static void trace(const char* name, const PPCContext& ctx) {
    if (++entries>65536) throw Boundary{"budget",0};
    if (ctx.r1.u32<0x71000000 || ctx.r1.u32>=0x71040000)
        throw Boundary{"stack",ctx.r1.u32};
    if (std::string_view(name)=="mtinit") mtinitEntered=true;
    if (std::string_view(name)=="rex_sub_828449E8") {
        if (!mtinitEntered || ctx.r3.u32!=1 || !tlsWritten || tlsSlot>=64 || !crtAllocation ||
            readBE<uint32_t>(0x70003000+tlsSlot*4)!=crtAllocation)
            throw Boundary{"mtinit failure",0};
        mtinitPassed=true;
    }
    if (entries<100) std::printf("enter %s\n",name);
}
static void hostCall(const char* name,PPCFunc* func,PPCContext& ctx,uint8_t* base) {
    trace(name,ctx);
    const std::string_view operation(name);
    if (ctx.r5.u32 && (operation=="rexcrt_memmove" || operation=="rexcrt_memset" || operation=="rexcrt_memcpy")) {
        // The unmodified host SDK hooks assume directly indexed pointers.
        // Do not pass guest aliases whose host address needs folding.
        auto direct=[&](uint32_t address) {
            checked(address,ctx.r5.u32);
            if (guestmem::Offset(address)!=address) throw Boundary{"crt-alias",address};
        };
        direct(ctx.r3.u32);
        if (operation!="rexcrt_memset") direct(ctx.r4.u32);
    }
    if (operation=="__imp__KeQuerySystemTime") {
        checked(ctx.r3.u32,8);
        if (guestmem::Offset(ctx.r3.u32)!=ctx.r3.u32) throw Boundary{"time-alias",ctx.r3.u32};
    }
    func(ctx,base);
    if (!mtinitPassed) {
        if (operation=="__imp__KeTlsAlloc") tlsSlot=ctx.r3.u32;
        if (operation=="rexcrt_RtlAllocateHeap") crtAllocation=ctx.r3.u32;
        if (operation=="__imp__KeTlsSetValue") tlsWritten=ctx.r3.u32==1;
    }
    if (entries<100) std::printf("return %s r3=%08x\n",name,ctx.r3.u32);
}

#define DEFINE_REX_FUNC(name) REX_EXTERN(nx_##name)
#define REX_FUNC_PROLOGUE() Frame frame; trace(__func__+3,ctx)
#define REX_QUERY_TIMEBASE() rex::chrono::Clock::QueryGuestTickCount()
#define REX_UNIMPLEMENTED(...) throw Boundary{"unimplemented",0}
#define REX_LOAD_U8(a) readBE<uint8_t>(a)
#define REX_LOAD_U16(a) readBE<uint16_t>(a)
#define REX_LOAD_U32(a) readBE<uint32_t>(a)
#define REX_LOAD_U64(a) readBE<uint64_t>(a)
#define REX_STORE_U8(a,v) writeBE<uint8_t>(a,v)
#define REX_STORE_U16(a,v) writeBE<uint16_t>(a,v)
#define REX_STORE_U32(a,v) writeBE<uint32_t>(a,v)
#define REX_STORE_U64(a,v) writeBE<uint64_t>(a,v)
#define REX_CALL_INDIRECT_FUNC(target) dispatch(uint32_t(target),ctx,base)
#define ppc_trap(ctx,base,index) throw Boundary{"ppc_trap",uint32_t(index)}
#include "boot_generated.inc"

int main(int argc,char** argv) try {
    if (argc!=3) return 2;
    std::setvbuf(stdout,nullptr,_IONBF,0);
    rex::chrono::Clock::set_guest_tick_frequency(50'000'000);
    auto file=std::filesystem::absolute(argv[1]).lexically_normal();
    constexpr uint32_t process=0x70000000,pcr=0x70001000,thread=0x70002000,tls=0x70003000;
    if (!arena.Reserve() || !arena.Commit(image::kImageBase,image::kImageSize)
        || !arena.Commit(process,0x20000) || !arena.Commit(0x71000000,0x40000))
        throw std::runtime_error("arena setup");
    auto* dest=checked(image::kImageBase,image::kImageSize);
    auto loaded=image::Stage(file,{reinterpret_cast<std::byte*>(dest),image::kImageSize});
    if (!loaded) throw std::runtime_error(image::Describe(loaded.error));
    if (loaded.info.stack_size!=0x40000 || loaded.info.tls_slots!=64)
        throw std::runtime_error("thread layout");
    if (!image::BindMetadata(arena,file) || !BindHeap(arena) || !guestmem::Bind(arena) ||
        !BindSync(arena,process,loaded.info.tls_slots) || !RegisterSyncThread(pcr,thread,tls))
        throw std::runtime_error("startup bindings");
    writeBE<uint32_t>(pcr,0x70010000);
    writeBE<uint8_t>(thread+0x72,1);
    writeBE<uint8_t>(thread+0x73,1);
    PPCContext ctx{};
    ctx.r1.u64=0x7103ff00;
    ctx.r13.u64=pcr;
    bool ok=false;
    try {
        nx_xstart(ctx,arena.Base());
        std::puts("Unexpected return from xstart");
    } catch (const Boundary& stop) {
        std::printf("Stopped before %s address=%08x lr=%08x r3=%08x entries=%u initializers=%u\n",
                    stop.name,stop.address,uint32_t(ctx.lr),ctx.r3.u32,entries,ctors);
        const std::string_view reached(stop.name);
        ok=reached==argv[2];
        if (ok && reached=="RockCentral")
            ok=mtinitPassed && ctors==65 && readBE<uint32_t>(tls+tlsSlot*4)==crtAllocation;
        if (ok && reached=="rex_sub_828449E8") {
            ok=mtinitEntered && ctx.r3.u32==1 && tlsWritten && tlsSlot<loaded.info.tls_slots &&
               crtAllocation && arena.Translate(crtAllocation,1) &&
               readBE<uint32_t>(tls+tlsSlot*4)==crtAllocation;
            if (!ok) std::puts("FAIL mtinit return or CRT thread storage");
        }
    }
    if (!DiscardStartupSync(pcr))
        throw std::runtime_error("startup thread cleanup");
    guestmem::Unbind();
    UnbindHeap();
    image::UnbindMetadata();
    if (ok) std::puts(mtinitPassed ? "PASS XAPI, mtinit and 65 ordered startup initializers" :
                     mtinitEntered ? "PASS XAPI heap, mtinit return, CRT allocation and thread TLS"
                                   : "PASS XAPI startup before mtinit");
    return ok ? 0 : 1;
} catch(const std::exception& e) {
    std::fprintf(stderr,"Failed setup or teardown: %s\n",e.what());
    return 2;
}
