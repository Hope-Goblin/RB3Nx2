// SPDX-License-Identifier: GPL-2.0-only
// Mirrors the ReXGlue 0.10.1 user_module, kernel_state, xboxkrnl_rtl
// and X_LDR_DATA_TABLE_ENTRY interfaces for the single main image.
#include "metadata.h"
#include "xex.h"
#include "../rexfs/mount.h"
#include <rex/ppc/context.h>
#include <rex/chrono/clock.h>
#include <rex/thread/timer_queue.h>
#include <bit>
#include <chrono>
#include <array>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

namespace band3::nx2::image {
namespace {
using Bytes=std::span<const uint8_t>;
using Arena=guestmem::Arena;
// These are variable imports from library 1. The staged record's low
// halfword is the xboxkrnl ordinal until it receives the guest address.
struct Variable { uint32_t slot,original,address; };
constexpr std::array variables={
    Variable{kExecutableImport,0x00010193,kModuleVariable},
    Variable{kHardwareImport,0x00010156,kHardwareInfo},
    Variable{kTimeStampImport,0x000100ad,kTimeStampBundle},
    Variable{kKernelVersionImport,0x00010158,kKernelVersion},
    Variable{kCommandLineImport,0x000101ae,kCommandLine},
    Variable{kEventTypeImport,0x0001000e,kEventObjectType},
    Variable{kThreadTypeImport,0x0001001b,kThreadObjectType},
    // KeDebugMonitorData points at a nullable pointer, as in ReXGlue's
    // standard runtime with no attached Xbox debug monitor.
    Variable{kDebugMonitorImport,0x00010059,kDebugMonitorSlot},
    Variable{kCertMonitorImport,0x00010266,kCertMonitorSlot},
    Variable{kVdDeviceImport,0x000101be,kVdGlobalDevice},
    Variable{kVdXamDeviceImport,0x000101bf,kVdGlobalXamDevice},
    Variable{kVdClockImport,0x000101c0,kVdGpuClockInMHz},
    Variable{kVdCalibrationImport,0x000101c1,kVdHSIOCalibrationLock}
};
constexpr uint32_t kImports=0x103ff;
struct Binding {
    Arena* arena{};
    uint8_t* base{};
    Bytes header{};
    size_t header_pages{};
    uint32_t system_flags{};
    std::weak_ptr<rex::thread::TimerQueueWaitItem> timer;
};
Binding active;
// KeTimeStampBundle is a guest data import, so direct PPC reads need a
// continuously refreshed word. Keep the callback independent of arena maps.
void refresh(void* pointer) {
    auto now=rex::chrono::Clock::QueryGuestUptimeMillis();
    __atomic_store_n(static_cast<uint32_t*>(pointer),std::byteswap(now),__ATOMIC_RELAXED);
}
uint32_t load(const uint8_t* p) noexcept {
    return uint32_t(p[0])<<24 | uint32_t(p[1])<<16 | uint32_t(p[2])<<8 | p[3];
}
void store(uint8_t* p,uint32_t word) noexcept {
    for(unsigned i=0;i<4;++i)p[i]=uint8_t(word>>(24-8*i));
}
bool range(size_t size,size_t at,size_t n) noexcept {
    return at<=size && n<=size-at;
}
uint32_t field(Bytes h,uint32_t key) noexcept {
    if(h.size()<24 || load(h.data())!=0x58455832 || load(h.data()+8)!=h.size())return 0;
    const uint32_t count=load(h.data()+20);
    if(count>128 || !range(h.size(),24,count*8))return 0;
    for(size_t i=0;i<count;++i){
        const size_t pos=24+i*8;
        if(load(h.data()+pos)!=key)continue;
        const size_t offset=load(h.data()+pos+4);
        const uint32_t kind=key&255;
        if(!kind)return uint32_t(offset);
        if(kind==1)return uint32_t(kGuestHeader+pos+4);
        if(offset<24+count*8 || (offset&3) || !range(h.size(),offset,4))return 0;
        const size_t length=kind==255?load(h.data()+offset):4*kind;
        if(length<4 || !range(h.size(),offset,length))return 0;
        return uint32_t(kGuestHeader+offset);
    }
    return 0;
}

// Verify the XEX import table owns the slot before redirecting it in RAM.
// Variable imports and function thunks are different records.
bool owns_imports(Bytes h,Bytes image) noexcept {
    const uint32_t addr=field(h,kImports);
    if(addr<kGuestHeader)return false;
    const size_t offset=addr-kGuestHeader;
    const Bytes libs=h.subspan(offset,load(h.data()+offset));
    if(libs.size()<12)return false;
    const size_t string_size=load(libs.data()+4), count=load(libs.data()+8);
    std::array<std::string_view,32> names{};
    if(!count || count>names.size() || string_size%4 || !range(libs.size(),12,string_size))
        return false;
    size_t at=12;
    for(size_t i=0;i<count;++i){
        if(at>=12+string_size)return false;
        const auto* start=libs.data()+at;
        const auto* end=static_cast<const uint8_t*>(std::memchr(start,0,12+string_size-at));
        if(!end || start==end)return false;
        names[i]=std::string_view(reinterpret_cast<const char*>(start),size_t(end-start));
        at=(at+names[i].size()+4)&~size_t(3);
    }
    std::array<bool,variables.size()> matched{};
    for(at=12+string_size;at<libs.size();){
        if(!range(libs.size(),at,40))return false;
        const uint8_t* library=libs.data()+at;
        const auto length=load(library), indexes=load(library+36);
        const size_t name=(indexes>>16)&255, n=indexes&0xffff;
        if(name>=count || length!=40+n*4 || !range(libs.size(),at,length))return false;
        for(size_t i=0;i<n;++i){
            const uint32_t record=load(library+40+i*4);
            if(record<kImageBase || record%4 || !range(image.size(),record-kImageBase,4))
                return false;
            for(size_t j=0;j<variables.size();++j){
                if(record!=variables[j].slot)continue;
                if(matched[j] || name!=1 || names[name]!="xboxkrnl.exe" ||
                   load(image.data()+(record-kImageBase))!=variables[j].original)return false;
                matched[j]=true;
            }
        }
        at+=length;
    }
    for(bool valid:matched)if(!valid)return false;
    return true;
}

bool matches(Bytes h,const Info& info) noexcept {
    const auto fmt=field(h,0x3ff), identity=field(h,0x40006);
    const auto base=field(h,0x10201), timestamp=field(h,0x18002);
    if(!fmt || !identity || !base || !timestamp)return false;
    const size_t at=fmt-kGuestHeader;
    return load(h.data()+at)>=16 && load(h.data()+at+4)==1 &&
           load(h.data()+(identity-kGuestHeader)+12)==info.title_id &&
           load(h.data()+(identity-kGuestHeader)+4)==info.version &&
           load(h.data()+(timestamp-kGuestHeader)+4)==info.timestamp &&
           load(h.data()+(base-kGuestHeader))==info.image_base &&
           field(h,0x10100)==info.entry_point && field(h,0x20200)==info.stack_size;
}
} // namespace

bool BindMetadata(Arena& arena,const std::filesystem::path& file) noexcept {
    if(active.arena)return false;
    auto* image=arena.Translate(kImageBase,kImageSize);
    if(!image)return false;
    try {
        const auto inspected=Inspect(file);
        if(!inspected)return false;
        const auto leaf=file.filename().u8string();
        const rexfs::Mount root(file.has_parent_path()?file.parent_path():std::filesystem::path("."));
        auto stream=root.Open(std::string_view(reinterpret_cast<const char*>(leaf.data()),leaf.size()));
        if(!stream)return false;
        std::array<uint8_t,24> first{};
        size_t got=0;
        if(!stream->Read(0,first.data(),first.size(),&got) || got!=first.size())return false;
        const size_t length=load(first.data()+8);
        if(length<first.size() || length>kModuleVariable-kGuestHeader ||
           length+inspected.info.stored_bytes!=stream->size())return false;
        std::vector<uint8_t> bytes(length);
        if(!stream->Read(0,bytes.data(),bytes.size(),&got) || got!=bytes.size() ||
           !matches(bytes,inspected.info) || !owns_imports(bytes,{image,kImageSize}))return false;
        const size_t rounded=(length+Arena::kPage-1)&~(Arena::kPage-1);
        for(size_t at=0;at<rounded;at+=Arena::kPage)
            if(arena.Translate(uint32_t(kGuestHeader+at),1))return false;
        if(arena.Translate(kModuleVariable,1) || arena.Translate(kDisplayPage,1) ||
           !arena.Commit(kGuestHeader,rounded))return false;
        if(!arena.Commit(kModuleVariable,Arena::kPage)){
            arena.Decommit(kGuestHeader,rounded);
            return false;
        }
        if(!arena.Commit(kDisplayPage,Arena::kPage)){
            arena.Decommit(kModuleVariable,Arena::kPage);
            arena.Decommit(kGuestHeader,rounded);
            return false;
        }
        auto* header=arena.Translate(kGuestHeader,length);
        auto* variable=arena.Translate(kModuleVariable,4);
        auto* hardware=arena.Translate(kHardwareInfo,16);
        auto* bundle=arena.Translate(kTimeStampBundle,24);
        auto* version=arena.Translate(kKernelVersion,8);
        auto* command=arena.Translate(kCommandLine,kCommandLineBytes);
        auto* module=arena.Translate(kModuleEntry,0x64);
        auto* eventType=arena.Translate(kEventObjectType,28);
        auto* threadType=arena.Translate(kThreadObjectType,28);
        auto* display=arena.Translate(kDisplayPage,Arena::kPage);
        if(!header || !variable || !hardware || !bundle || !version || !command || !module ||
           !eventType || !threadType || !display){
            arena.Decommit(kDisplayPage,Arena::kPage);
            arena.Decommit(kModuleVariable,Arena::kPage);
            arena.Decommit(kGuestHeader,rounded);
            return false;
        }
        std::memcpy(header,bytes.data(),length);
        store(module+0x1c,inspected.info.image_base);
        store(module+0x20,inspected.info.image_size);
        store(module+0x38,inspected.info.image_size);
        store(module+0x3c,inspected.info.entry_point);
        store(module+0x50,inspected.info.timestamp);
        store(module+0x58,kGuestHeader);
        store(variable,kModuleEntry);
        // ReXGlue 0.10.1 xboxkrnl_module.cpp models the Xbox 360's six
        // hardware threads. These are guest properties, independent of host.
        store(hardware,0x20);
        hardware[4]=6;
        // Upstream XboxKrnlVersion is a compatibility value for the guest.
        // ExLoadedCommandLine points directly to a writable, quoted ANSI
        // string. Keep the SDK's default argument and 1 KiB allocation.
        store(version,0x0002ffff);
        store(version+4,0xffff8000);
        constexpr char launch[]="\"default.xex\"";
        static_assert(sizeof launch<=kCommandLineBytes);
        std::memcpy(command,launch,sizeof launch);
        // ReXGlue kernel_state.cpp only populates the X_OBJECT_TYPE pool
        // tags. These descriptors identify object types, not open handles.
        std::memcpy(eventType+0x18,"Evnt",4);
        std::memcpy(threadType+0x18,"Thrd",4);
        // xboxkrnl_video.cpp starts with two null device pointers. The title
        // populates them later. The GPU clock is the guest frequency.
        store(display+(kVdGpuClockInMHz-kDisplayPage),500);
        // Static X_RTL_CRITICAL_SECTION, equivalent to the SDK initializer
        // with spin count 10,000. BindSync runs after this metadata setup.
        auto* lock=display+(kVdHSIOCalibrationLock-kDisplayPage);
        lock[0]=1;
        lock[1]=(10000+255)>>8;
        store(lock+0x10,0xffffffffu);
        // ReXGlue leaves all other fields zeroed. The timer queue may
        // coalesce delayed callbacks, so always sample the guest clock.
        using Timer=rex::thread::TimerQueueWaitItem;
        std::weak_ptr<Timer> timer;
        try {
            const auto interval=std::chrono::milliseconds(1);
            refresh(bundle+16);
            timer=rex::thread::QueueTimerRecurring(refresh,bundle+16,
                                                    Timer::clock::now()+interval,interval);
        } catch(...) {}
        if(timer.expired()){
            arena.Decommit(kDisplayPage,Arena::kPage);
            arena.Decommit(kModuleVariable,Arena::kPage);
            arena.Decommit(kGuestHeader,rounded);
            return false;
        }
        for(auto item:variables)store(image+(item.slot-kImageBase),item.address);
        // Keep the flags from the source snapshot, independent of later
        // writes by the guest to its own header replica.
        active={&arena,arena.Base(),{header,length},rounded,field(bytes,0x30000),timer};
        return true;
    } catch(...) { return false; }
}

void UnbindMetadata() noexcept {
    if(auto timer=active.timer.lock())timer->Disarm();
    if(active.arena && active.arena->Base()==active.base){
        auto& arena=*active.arena;
        for(auto item:variables){
            auto* slot=arena.Translate(item.slot,4);
            if(slot && load(slot)==item.address)store(slot,item.original);
        }
        arena.Decommit(kDisplayPage,Arena::kPage);
        arena.Decommit(kModuleVariable,Arena::kPage);
        arena.Decommit(kGuestHeader,active.header_pages);
    }
    active={};
}

extern "C" REX_FUNC(__imp__RtlImageXexHeaderField) {
    ctx.r3.u64=base && base==active.base && ctx.r3.u32==kGuestHeader
        ? field(active.header,ctx.r4.u32) : 0;
}

// ReXGlue 0.10.1 xboxkrnl_modules.cpp treats the argument as a bit
// index in XEX_HEADER_SYSTEM_FLAGS. Out-of-range requests fail closed.
extern "C" REX_FUNC(__imp__XexCheckExecutablePrivilege) {
    const auto bit=ctx.r3.u32;
    ctx.r3.u64=base && base==active.base && bit<32 &&
               (active.system_flags & (uint32_t(1)<<bit))!=0;
}

// Follow X_KPCR and X_KTHREAD as in xboxkrnl_threading.cpp. The owning
// runtime must keep the current thread's PCR and KTHREAD mapped. An absent
// thread has no process context and reports X_PROCTYPE_IDLE.
extern "C" REX_FUNC(__imp__KeGetCurrentProcessType) {
    ctx.r3.u64=0;
    if(!base || base!=active.base || !active.arena)return;
    const auto* pcr=active.arena->Translate(ctx.r13.u32,0x154);
    if(!pcr)return;
    if(load(pcr+0x150)){
        ctx.r3.u64=pcr[0x0c];
        return;
    }
    const auto* thread=active.arena->Translate(load(pcr+0x100),0x74);
    if(thread)ctx.r3.u64=thread[0x73];
}

// ReXGlue 0.10.1 xam_info.cpp models a VGA-capable output and uses
// XLanguage::kEnglish for an NTSC-U title. These are guest-facing XAM
// settings and make no assertion about a physical cable or system locale.
extern "C" REX_FUNC(__imp__XGetAVPack) {
    (void)base;
    ctx.r3.u64=6;
}
extern "C" REX_FUNC(__imp__XGetLanguage) {
    (void)base;
    ctx.r3.u64=1;
}
} // namespace band3::nx2::image
