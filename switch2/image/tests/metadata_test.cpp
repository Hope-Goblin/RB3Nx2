// SPDX-License-Identifier: GPL-2.0-only
// Host ABI test with the caller's unencrypted, staged Deluxe input.
#include "../metadata.h"
#include "../xex.h"
#include "../../guest/sync.h"
#include <rex/ppc/context.h>
#include <cassert>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <thread>
#include <vector>

extern "C" REX_FUNC(__imp__RtlImageXexHeaderField);
extern "C" REX_FUNC(__imp__KeGetCurrentProcessType);
extern "C" REX_FUNC(__imp__XexCheckExecutablePrivilege);
extern "C" REX_FUNC(__imp__XGetAVPack);
extern "C" REX_FUNC(__imp__XGetLanguage);
extern "C" REX_FUNC(__imp__RtlEnterCriticalSection);
extern "C" REX_FUNC(__imp__RtlLeaveCriticalSection);
using namespace band3::nx2;
using namespace image;

uint32_t word32(const uint8_t* p) {
    assert(p);
    return uint32_t(p[0])<<24 | uint32_t(p[1])<<16 | uint32_t(p[2])<<8 | p[3];
}

int main(int argc,char** argv){
    assert(argc==2);
    auto file=std::filesystem::absolute(argv[1]).lexically_normal();
    guestmem::Arena arena;
    assert(arena.Reserve());
    assert(!BindMetadata(arena,file));
    assert(arena.Commit(kImageBase,kImageSize));
    auto* bytes=arena.Translate(kImageBase,kImageSize);
    assert(bytes);
    assert(Stage(file,std::as_writable_bytes(std::span(bytes,kImageSize))));
    const auto used=arena.CommittedBytes();
    auto* slot=arena.Translate(kExecutableImport,4);
    struct Record {uint32_t slot,original,address;};
    constexpr Record records[]={
        {kDebugMonitorImport,0x10059,kDebugMonitorSlot},
        {kCertMonitorImport,0x10266,kCertMonitorSlot},
        {kEventTypeImport,0x1000e,kEventObjectType},{kThreadTypeImport,0x1001b,kThreadObjectType},
        {kVdDeviceImport,0x101be,kVdGlobalDevice},{kVdXamDeviceImport,0x101bf,kVdGlobalXamDevice},
        {kVdClockImport,0x101c0,kVdGpuClockInMHz},{kVdCalibrationImport,0x101c1,kVdHSIOCalibrationLock}
    };
    for(auto r:records){
        auto* ptr=arena.Translate(r.slot,4);
        assert(word32(ptr)==r.original);
        ptr[3]^=1;
        assert(!BindMetadata(arena,file) && arena.CommittedBytes()==used);
        ptr[3]^=1;
    }
    assert(arena.Commit(kDisplayPage,4096));
    auto* occupied=arena.Translate(kDisplayPage,1);
    occupied[0]=42;
    assert(!BindMetadata(arena,file) && occupied[0]==42 && arena.CommittedBytes()==used+4096);
    assert(arena.Decommit(kDisplayPage,4096));
    auto* commandSlot=arena.Translate(kCommandLineImport,4);
    auto* versionSlot=arena.Translate(kKernelVersionImport,4);
    assert(word32(commandSlot)==0x101ae && word32(versionSlot)==0x10158);
    for(auto* target:{commandSlot,versionSlot}){
        target[3]^=1;
        assert(!BindMetadata(arena,file) && arena.CommittedBytes()==used);
        target[3]^=1;
    }
    auto* timeSlot=arena.Translate(kTimeStampImport,4);
    assert(word32(timeSlot)==0x100ad);
    timeSlot[3]^=1;
    assert(!BindMetadata(arena,file) && arena.CommittedBytes()==used);
    timeSlot[3]^=1;
    auto* hwslot=arena.Translate(kHardwareImport,4);
    assert(word32(hwslot)==0x10156);
    hwslot[3]^=1;
    assert(!BindMetadata(arena,file) && arena.CommittedBytes()==used);
    hwslot[3]^=1;
    assert(word32(slot)==0x10193);
    slot[3]^=1;
    assert(!BindMetadata(arena,file) && arena.CommittedBytes()==used);
    slot[3]^=1;
    assert(arena.Commit(kGuestHeader,4096));
    assert(!BindMetadata(arena,file) && word32(slot)==0x10193);
    assert(arena.Decommit(kGuestHeader,4096));
    assert(BindMetadata(arena,file));
    assert(!BindMetadata(arena,file));
    assert(word32(commandSlot)==kCommandLine && word32(versionSlot)==kKernelVersion);
    for(auto r:records)assert(word32(arena.Translate(r.slot,4))==r.address);
    assert(!word32(arena.Translate(kDebugMonitorSlot,4)));
    assert(!word32(arena.Translate(kCertMonitorSlot,4)));
    assert(!std::memcmp(arena.Translate(kEventObjectType,28)+0x18,"Evnt",4));
    assert(!std::memcmp(arena.Translate(kThreadObjectType,28)+0x18,"Thrd",4));
    for(auto addr:{kVdGlobalDevice,kVdGlobalXamDevice}){
        auto* data=arena.Translate(addr,4);
        assert(data && !(addr%32) && !word32(data));
        assert(data==arena.TranslatePhysical(addr,4) && data==arena.Translate(addr+0x20000000,4));
        data[3]=9;
        assert(word32(arena.Translate(addr+0x20000000,4))==9);
    }
    assert(word32(arena.Translate(kVdGpuClockInMHz,4))==500);
    auto* lock=arena.Translate(kVdHSIOCalibrationLock,28);
    assert(lock && lock[0]==1 && lock[1]==40 && word32(lock+16)==UINT32_MAX);
    constexpr uint32_t syncBase=0x71000000;
    assert(arena.Commit(syncBase,0x4000) && BindSync(arena,syncBase));
    assert(RegisterSyncThread(syncBase+0x1000,syncBase+0x2000,syncBase+0x3000));
    PPCContext worker{};
    worker.r13.u64=syncBase+0x1000;
    worker.r3.u64=kVdHSIOCalibrationLock;
    __imp__RtlEnterCriticalSection(worker,arena.Base());
    assert(word32(lock+20)==1 && word32(lock+24)==syncBase+0x2000);
    worker.r3.u64=kVdHSIOCalibrationLock+0x20000000;
    __imp__RtlLeaveCriticalSection(worker,arena.Base());
    assert(word32(lock+16)==UINT32_MAX && !word32(lock+20) && !word32(lock+24));
    assert(UnregisterSyncThread(syncBase+0x1000) && UnbindSync());
    assert(arena.Decommit(syncBase,0x4000));
    auto* cmd=arena.Translate(kCommandLine,kCommandLineBytes);
    constexpr char expected[]="\"default.xex\"";
    assert(cmd && !std::memcmp(cmd,expected,sizeof expected));
    for(size_t i=sizeof expected;i<kCommandLineBytes;++i)assert(!cmd[i]);
    cmd[kCommandLineBytes-1]=1;
    auto* version=arena.Translate(kKernelVersion,8);
    assert(word32(version)==0x0002ffff && word32(version+4)==0xffff8000);
    assert(word32(hwslot)==kHardwareInfo);
    assert(word32(timeSlot)==kTimeStampBundle);
    auto* bundle=arena.Translate(kTimeStampBundle,24);
    assert(bundle);
    for(size_t i=0;i<24;++i)if(i<16 || i>=20)assert(!bundle[i]);
    auto uptime=[&]{
        return std::byteswap(__atomic_load_n(reinterpret_cast<uint32_t*>(bundle+16),__ATOMIC_RELAXED));
    };
    const uint32_t start=uptime();
    for(int i=0;i<100 && uptime()==start;++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    assert(uptime()>start);
    auto* hw=arena.Translate(kHardwareInfo,16);
    assert(word32(hw)==0x20 && hw[4]==6);
    for(size_t i=5;i<16;++i)assert(!hw[i]);
    const auto pvar=word32(slot);
    const auto handle=word32(arena.Translate(pvar,4));
    const auto header=word32(arena.Translate(handle+0x58,4));
    assert(pvar==kModuleVariable && handle==kModuleEntry && header==kGuestHeader);
    assert(word32(arena.Translate(handle+0x1c,4))==kImageBase);
    assert(word32(arena.Translate(handle+0x38,4))==kImageSize);
    assert(word32(arena.Translate(handle+0x3c,4))==kEntryPoint);
    auto* h=arena.Translate(header,0x3000);
    assert(h);
    std::vector<uint8_t> original(0x3000);
    std::ifstream in(file,std::ios::binary);
    in.read(reinterpret_cast<char*>(original.data()),original.size());
    assert(in.good() && !std::memcmp(h,original.data(),original.size()));
    PPCContext ctx{};
    auto get=[&](uint32_t address,uint32_t key){
        ctx.r3.u64=address;
        ctx.r4.u64=key;
        __imp__RtlImageXexHeaderField(ctx,arena.Base());
        return ctx.r3.u64;
    };
    assert(get(header,0x10100)==kEntryPoint);
    assert(get(header,0x20200)==0x40000);
    const auto base_pointer=get(header,0x10201);
    assert(base_pointer>header && base_pointer<header+0x3000 &&
           word32(arena.Translate(uint32_t(base_pointer),4))==kImageBase);
    assert(get(header,0x40006)==header+0x1ad4);
    assert(get(header,0x103ff)==header+0x2660);
    assert(get(header,0x20104)==header+0x1ac4);
    assert(!get(header,0x20401)); // missing default heap size uses XapiInitHeap fallback
    assert(!get(header+4,0x10100) && !get(0,0x10100));
    auto query=[&](PPCFunc* fn,uint32_t argument=0){
        ctx.r3.u64=argument;
        fn(ctx,arena.Base());
        return ctx.r3.u64;
    };
    assert(query(__imp__XGetAVPack)==6 && query(__imp__XGetLanguage)==1);
    const auto flags=get(header,0x30000);
    assert(flags==0x40004200);
    for(unsigned bit=0;bit<32;++bit)
        assert(query(__imp__XexCheckExecutablePrivilege,bit)==((flags>>bit)&1));
    assert(!query(__imp__XexCheckExecutablePrivilege,32));
    assert(!query(__imp__XexCheckExecutablePrivilege,UINT32_MAX));
    assert(!query(__imp__XexCheckExecutablePrivilege,10));
    ctx.r13.u64=0;
    assert(!query(__imp__KeGetCurrentProcessType));
    constexpr uint32_t pcr=0x60010000, thread=0x60011000;
    assert(arena.Commit(pcr,0x2000));
    auto* cpu=arena.Translate(pcr,0x154);
    auto* object=arena.Translate(thread,0x74);
    assert(cpu && object);
    ctx.r13.u64=pcr;
    assert(!query(__imp__KeGetCurrentProcessType));
    for(unsigned i=0;i<4;++i)cpu[0x100+i]=uint8_t(thread>>(24-8*i));
    object[0x73]=1;
    assert(query(__imp__KeGetCurrentProcessType)==1);
    cpu[0x153]=1;
    cpu[0x0c]=2;
    assert(query(__imp__KeGetCurrentProcessType)==2);
    cpu[0x153]=0;
    assert(query(__imp__KeGetCurrentProcessType)==1);
    assert(arena.Decommit(pcr,0x2000));
    assert(!query(__imp__KeGetCurrentProcessType));
    h[20]=0xff;
    assert(!get(header,0x10100));
    h[20]=0;
    UnbindMetadata();
    assert(arena.CommittedBytes()==used && word32(slot)==0x10193 && word32(hwslot)==0x10156);
    assert(word32(timeSlot)==0x100ad);
    assert(word32(commandSlot)==0x101ae && word32(versionSlot)==0x10158);
    for(auto r:records)assert(word32(arena.Translate(r.slot,4))==r.original);
    assert(!arena.Translate(kDisplayPage,1));
    assert(!get(header,0x10100));
    assert(!query(__imp__XexCheckExecutablePrivilege,9));
    assert(BindMetadata(arena,file));
    assert(!arena.Translate(kCommandLine,kCommandLineBytes)[kCommandLineBytes-1]);
    UnbindMetadata();
    std::puts("PASS module handle and hardware variables, XEX header staging, PPC header queries, heap fallback, teardown");
    std::puts("PASS KeTimeStampBundle import, guest uptime progression, teardown and rebind");
    std::puts("PASS writable quoted command line, SDK kernel version and slot validation");
    std::puts("PASS event and thread descriptors, physical display slots and calibration lock through aliases");
    std::puts("PASS 32 source privilege bits, invalid requests, title and DPC process types, AV and language");
}
