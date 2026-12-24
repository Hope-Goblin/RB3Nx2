// SPDX-License-Identifier: GPL-2.0-only
// Xbox file services using the ReXGlue 0.10.1 PPC ABI. Disc streams stay
// read-only. Files in a mounted save package and three Deluxe settings
// files are edited in memory, then replaced whole on flush or close.
#include "files.h"
#include "events.h"
#include "notify.h"
#include "content.h"
#include "save_data.h"
#include "worker_hooks.h"
#include "../startup_log.h"
#include "load_audio.h"
#include "../image/xex.h"
#include "../image/metadata.h"
#include "../rexfs/mount.h"
#include <rex/ppc/context.h>
#include <algorithm>
#include <array>
#include <bit>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <memory>
#include <string_view>
#include <vector>
#ifdef __SWITCH2__
#include <switch.h>
#endif

namespace band3::nx2 {
namespace file_io {
using U=uint32_t;
using D=uint64_t;
using B=uint8_t;
constexpr U invalid=0xc000000d, access=0xc0000022, missing=0xc0000034,
            badHandle=0xc0000008, unsupported=0xc00000bb, eof=0xc0000011,
            badLength=0xc0000004, badClass=0xc0000003, ioError=0xc0000185;
constexpr size_t settingLimit=1u<<20;
constexpr U diskFull=0xc000007f,collision=0xc0000035;
struct Setting {
    std::vector<B> bytes;
    bool present=false;
    // Empty while saving is unavailable. The file then lasts this session.
    std::filesystem::path disk{};
    bool dirty=false;
    size_t limit=settingLimit;
};
bool persist(Setting& s){
    if(!s.dirty || s.disk.empty())return true;
    if(!saves::Store(s.disk,s.bytes))return false;
    s.dirty=false;
    return true;
}
constexpr std::array<std::string_view,3> names{"dx_settings.dta","dx_modifiers.dta","dx_values.dta"};
std::array<Setting,names.size()> settings{};
bool matches(std::string_view value,std::string_view lower){
    return value.size()==lower.size() && std::equal(value.begin(),value.end(),lower.begin(),
        [](char a,char b){return (a>='A' && a<='Z'?a+('a'-'A'):a)==b;});
}
struct File {
    std::unique_ptr<rexfs::Stream> stream;
    D pos=0;
    Setting* setting=nullptr;
    std::shared_ptr<Setting> owner;
    bool directory=false;
    bool synchronous=false,writable=false,appendOnly=false;
    bool inMemory() const {return setting && setting->present;}
    size_t size() const {return inMemory()?setting->bytes.size():stream?stream->size():0;}
    bool copy(size_t at,B* dest,size_t n,size_t* got){
        if(!inMemory())return stream && stream->Read(at,dest,n,got);
        *got=std::min(n,setting->bytes.size()-at);
        std::memcpy(dest,setting->bytes.data()+at,*got);
        return true;
    }
};
std::mutex mutex;
guestmem::Arena* arena=nullptr;
std::unique_ptr<rexfs::Mount> mount;
#ifndef __SWITCH2__
std::filesystem::path volumeRoot;
#endif
std::map<U,File> files;
// Two handles to one save file share its contents.
std::map<std::filesystem::path,std::weak_ptr<Setting>> saved;
U serial=0;
template<class T> T get(const B* src){
    T val;
    std::memcpy(&val,src,sizeof val);
    return std::byteswap(val);
}
template<class T> void put(B* dst,T val) {
    val=std::byteswap(val);
    std::memcpy(dst,&val,sizeof val);
}
B* pointer(U address,size_t n,bool writing=true){
    if(!arena || !address)return nullptr;
    const size_t offset=guestmem::Offset(address);
    constexpr size_t table=image::kImageBase+image::kImageSize;
    constexpr size_t end=table+2ull*(image::kCodeSize+65536);
    // Filenames may be literals in read-only title data. No request can
    // access host function pointers or overwrite protected image pages.
    if(offset<end && offset+n>table)return nullptr;
    if(writing && ((offset<table && offset+n>image::kImageBase+0xe60000) ||
       (offset<image::kImageBase+0xc60000 && offset+n>image::kImageBase) ||
       (offset<image::kModuleVariable+0x1000 && offset+n>image::kGuestHeader)))
        return nullptr;
    return arena->Translate(address,n);
}
const B* input(U address,size_t n){return pointer(address,n,false);}
U finish(B* iosb,U code,U info=0){
    if(iosb){put(iosb,code);put(iosb+4,info);}
    return code;
}
// The D3D shutdown path tries to remove a temporary capture volume alias.
// NX2 exposes only fixed read-only mount points. There is no mutable object
// namespace and no request here may alter a host filesystem link.
U linkStatus(U path,U target,bool create){
    auto validName=[](U p){
        auto* a=input(p,8);
        if(!a)return false;
        U n=get<uint16_t>(a);
        if(!n || n>1024 || n>get<uint16_t>(a+2))return false;
        auto* bytes=input(get<U>(a+4),n);
        return bytes && !std::memchr(bytes,0,n);
    };
    if(!validName(path) || (create && !validName(target)))return invalid;
    return create?access:missing;
}
U resolve(U attrs,File& file,bool mutation=false){
    auto* a=input(attrs,12);
    if(!a || !mount)return invalid;
    const auto root=get<U>(a);
    if(root!=0 && root!=0xfffffffdu)return unsupported;
    auto* ansi=input(get<U>(a+4),8);
    if(!ansi)return invalid;
    auto n=get<uint16_t>(ansi);
    if(!n || n>1024 || n>get<uint16_t>(ansi+2))return invalid;
    auto* name=input(get<U>(ansi+4),n);
    if(!name)return invalid;
    std::string_view s(reinterpret_cast<const char*>(name),n);
    if(s.find('\0')!=s.npos)return invalid;
    if(const auto at=saves::Locate(s);at.mounted){
        if(at.directory){file.directory=true;return 0;}
        if(at.path.empty())return invalid;
        auto& entry=saved[at.path];
        file.owner=entry.lock();
        if(!file.owner){
            file.owner=std::make_shared<Setting>();
            file.owner->disk=at.path;
            file.owner->limit=saves::fileLimit;
            file.owner->present=saves::Load(at.path,file.owner->bytes);
            entry=file.owner;
        }
        file.setting=file.owner.get();
        return file.inMemory()?0:missing;
    }
    // The Deluxe title opens its patch through the disc alias. Never
    // pass DOS roots, host drive letters or device names to stdio.
    if(s.starts_with("\\??\\"))s.remove_prefix(4);
    auto key=s;
    if(s.size()>=3 && (s[0]=='D' || s[0]=='d') && s[1]==':' && (s[2]=='/' || s[2]=='\\')){
        s.remove_prefix(3);
        key=s;
    }else if(s.size()>=6 && matches(s.substr(0,5),"game:") && (s[5]=='/' || s[5]=='\\')){
        key.remove_prefix(6);
    }
    // No path normalization into the overlay: only exact root basenames.
    for(size_t i=0;i<names.size();++i)if(matches(key,names[i])){
        file.setting=&settings[i];
        if(file.inMemory())return 0;
        break;
    }
    if(mutation && !file.setting)return access;
    file.stream=mount->Open(s);
#ifdef BAND3_NX2_FULL_HOST
    std::printf("Title read %.*s  %s\n",int(s.size()),s.data(),file.stream?"opened":"absent");
#endif
    return file.stream?0:missing;
}
U open(PPCContext& c,bool create){
    auto* result=pointer(c.r3.u32,4);
    auto* status=pointer(c.r6.u32,8);
    if(!result || (c.r6.u32 && !status))return invalid;
    U options=c.r7.u32;
    if(create){
        if(c.r1.u32>UINT32_MAX-0x54)return invalid;
        auto* stack=input(c.r1.u32+0x54,4);
        if(!stack)return invalid;
        options=get<U>(stack);
    }
    put<U>(result,0xffffffffu);
    const U disposition=create?c.r10.u32:1,rights=c.r4.u32;
    const bool writing=(rights&0x40000006u)!=0;
    const bool mutation=(rights&0x520d0156u) || disposition!=1;
    if(disposition>5 || (rights&0x120d0040u) || (options&0x1000) || (mutation && !writing))
        return finish(status,access);
    if(files.size()>=192 || serial>=0xffffff)return finish(status,0xc000011f);
    File f{};
    f.synchronous=(options&0x30u)!=0; // FILE_SYNCHRONOUS_IO_ALERT or NONALERT
    const U error=resolve(c.r5.u32,f,mutation);
    if((options&1) && !f.directory)return finish(status,unsupported);
    if(error && error!=missing)return finish(status,error);
    if(error && (!writing || disposition==1 || disposition==4))return finish(status,missing);
    U outcome=1; // FILE_OPENED
    if(writing && !f.directory){
        if(!f.setting)return finish(status,access);
        if(!error && disposition==2)return finish(status,collision);
        f.writable=true;
        f.appendOnly=!(rights&0x40000002u);
        auto& slot=*f.setting;
        const bool truncate=disposition==0 || disposition==4 || disposition==5;
        if(error || truncate || !slot.present){
            std::vector<B> value;
            if(!error && !truncate){
                if(f.size()>slot.limit)return finish(status,diskFull);
                value.resize(f.size());
                size_t got=0;
                if(!value.empty() && (!f.copy(0,value.data(),value.size(),&got) ||
                    got!=value.size()))return finish(status,ioError);
            }
            slot.bytes=std::move(value);
            slot.present=slot.dirty=true;
        }
        f.stream.reset();
        if(error)outcome=2; // FILE_CREATED
        else if(truncate)outcome=disposition?3:0;
#ifdef BAND3_NX2_FULL_HOST
        std::printf("Writable file open %s, disposition %u, result %u\n",
            slot.disk.string().c_str(),disposition,outcome);
#endif
    }
    const U handle=0x5a000000u|++serial;
    files.emplace(handle,std::move(f));
    put(result,handle);
    return finish(status,0,outcome);
}
void describe(B* out,D size,bool setting){
    std::memset(out,0,56);
    // Immutable, byte-addressable view. No SD timestamp is exposed.
    put<D>(out+32,size);
    put<D>(out+40,size);
    put<U>(out+48,setting?0x80u:1u); // normal or read-only
}
U attributes(PPCContext& c){
    auto* info=pointer(c.r4.u32,56);
    if(!info)return invalid;
    File f;
    const U error=resolve(c.r3.u32,f);
    if(error)return error==missing?0xc000000f:error;
    describe(info,f.size(),f.setting!=nullptr);
    return 0;
}
U info(PPCContext& c,bool set){
    auto* iosb=pointer(c.r4.u32,8);
    if(c.r4.u32 && !iosb)return invalid;
    auto it=files.find(c.r3.u32);
    if(it==files.end())return finish(iosb,badHandle);
    auto& f=it->second;
    const U kind=c.r7.u32;
    // A size hint needs no action, contents grow on demand.
    if(set && kind==19 && f.writable)return finish(iosb,0);
    if(set && kind!=14 && !(kind==20 && f.writable))return finish(iosb,access);
    const U n=(kind==14 || (set && kind==20))?8:kind==34?56:kind==17?4:0;
    if(!n)return finish(iosb,badClass);
    if(c.r6.u32<n)return finish(iosb,badLength);
    auto* dst=pointer(c.r5.u32,n,!set);
    if(!dst)return finish(iosb,invalid);
    if(set){
        const D value=get<D>(dst);
        if(value>INT64_MAX)return finish(iosb,invalid);
        if(kind==20){
            if(value>f.setting->limit)return finish(iosb,diskFull);
            if(f.appendOnly)return finish(iosb,access);
            f.setting->bytes.resize(size_t(value));
            f.setting->dirty=true;
        }else f.pos=value;
        return finish(iosb,0);
    }
    if(kind==14)put(dst,f.pos);
    else if(kind==17)put<U>(dst,0);
    else describe(dst,f.size(),f.setting!=nullptr);
    return finish(iosb,0,n);
}
U volume(PPCContext& c){
    auto* iosb=pointer(c.r4.u32,8);
    if(c.r4.u32 && !iosb)return invalid;
    const auto it=files.find(c.r3.u32);
    if(it==files.end())return finish(iosb,badHandle);
    const bool saving=it->second.directory || it->second.owner;
    const U kind=c.r7.u32;
    const U n=(kind==1 || kind==3)?24:kind==4?8:kind==5?16:0;
    if(!n)return finish(iosb,badClass);
    if(c.r6.u32<n)return finish(iosb,badLength);
    auto* dst=pointer(c.r5.u32,n);
    if(!dst)return finish(iosb,invalid);
    if(kind==3 && saving){
        put<D>(dst,saves::capacityBytes/4096);
        put<D>(dst+8,saves::freeBytes/4096);
        put<U>(dst+16,8);
        put<U>(dst+20,512);
    }else if(kind==3){
        // Expose the mounted medium's capacity as 4 KiB allocation units.
        // The title may not allocate any space through this read-only view.
#ifdef __SWITCH2__
        auto* sd=fsdevGetDeviceFileSystem("sdmc");
        s64 capacity=0;
        if(!sd || R_FAILED(fsFsGetTotalSpace(sd,"/",&capacity)) || capacity<0)
            return finish(iosb,ioError);
#else
        std::error_code ec;
        const auto capacity=std::filesystem::space(volumeRoot,ec).capacity;
        if(ec || capacity==UINTMAX_MAX)return finish(iosb,ioError);
#endif
        put<D>(dst,D(capacity)/4096);
        put<D>(dst+8,0);
        put<U>(dst+16,8);
        put<U>(dst+20,512);
    }else if(kind==4){
        put<U>(dst,0x22); // FILE_DEVICE_UNKNOWN, as in ReXGlue
        put<U>(dst+4,saving?0u:2u); // FILE_READ_ONLY_DEVICE
    }else if(kind==5){
        put<U>(dst,saving?0u:0x80000u); // FILE_READ_ONLY_VOLUME
        put<U>(dst+4,255);
        put<U>(dst+8,4);
        std::memcpy(dst+12,"game",4);
    }else{
        // No label, host timestamp or serial number for the virtual mount.
        std::memset(dst,0,n);
        return finish(iosb,0,17);
    }
    return finish(iosb,0,n);
}
U flush(PPCContext& c){
    auto* iosb=pointer(c.r4.u32,8);
    if(c.r4.u32 && !iosb)return invalid;
    const auto it=files.find(c.r3.u32);
    if(it==files.end())return finish(iosb,badHandle);
    if(it->second.writable && it->second.setting && !persist(*it->second.setting))return finish(iosb,ioError);
    return finish(iosb,0);
}
U read(PPCContext& c,bool scatter){
    auto* iosb=pointer(c.r7.u32,8);
    if(c.r7.u32 && !iosb)return invalid;
    auto it=files.find(c.r3.u32);
    if(it==files.end())return finish(iosb,badHandle);
    if(c.r5.u32&~1u)return finish(iosb,unsupported); // No APC delivery.
    auto& f=it->second;
    D pos=f.pos;
    if(c.r10.u32){
        auto* p=input(c.r10.u32,8);
        if(!p)return finish(iosb,invalid);
        const D value=get<D>(p);
        if(value<=INT64_MAX)pos=value;
        else if(value!=UINT64_MAX && value!=UINT64_MAX-1)return finish(iosb,invalid);
    }
    const U length=c.r9.u32,event=c.r4.u32;
    constexpr U page=4096;
    B* dest=nullptr;
    std::vector<B*> pages;
    if(length && scatter){
        // XFile::ReadScatter uses one big-endian 32-bit pointer per page.
        // Snapshot all destinations first. An earlier segment can overwrite
        // the guest's list and must never redirect a later host write.
        const U count=1+(length-1)/page;
        const auto* list=input(c.r8.u32,count*sizeof(U));
        if(!list)return finish(iosb,invalid);
        pages.reserve(count);
        for(U i=0;i<count;++i){
            const U address=get<U>(list+i*sizeof(U));
            auto* p=pointer(address,std::min(page,length-i*page));
            if(!p)return finish(iosb,invalid);
            pages.push_back(p);
        }
    }else if(length){
        dest=pointer(c.r8.u32,length);
        if(!dest)return finish(iosb,invalid);
    }
    if(event && !SetReadEvent(*arena,event,false))return finish(iosb,badHandle);
    U total=0,status=0;
    while(total<length){
        if(pos+total>=f.size()){
            if(!total)status=eof;
            break;
        }
        U size=length-total;
        if(scatter){
            // Adjacent segments can share one SD seek and read.
            const U index=total/page;
            dest=pages[index];
            size=std::min(page,size);
            for(size_t next=index+1;next<pages.size() && pages[next]==dest+size;++next)
                size+=std::min(page,length-total-size);
        }
        size_t got=0;
        if(!f.copy(size_t(pos+total),dest,size,&got)){status=ioError;break;}
        total+=U(got);
        if(got<size)break;
    }
    if(total)f.pos=pos+total;
    finish(iosb,status,total);
    // Signal only after publishing the final bytes and status. Match the
    // SDK's immediate completion of asynchronous event-backed requests.
    if(event){
        if(!SetReadEvent(*arena,event,true))return finish(iosb,badHandle);
        if(!f.synchronous && iosb && (!status || (scatter && status==eof)))return 0x103;
    }
    return status;
}
U write(PPCContext& c){
    auto* iosb=pointer(c.r7.u32,8);
    if(c.r7.u32 && !iosb)return invalid;
    auto it=files.find(c.r3.u32);
    if(it==files.end())return finish(iosb,badHandle);
    auto& f=it->second;
    if(!f.writable || !f.inMemory())return finish(iosb,access);
    if(c.r5.u32&~1u)return finish(iosb,unsupported);
    D at=f.pos;
    if(c.r10.u32){
        auto* p=input(c.r10.u32,8);
        if(!p)return finish(iosb,invalid);
        const D requested=get<D>(p);
        if(requested==UINT64_MAX)at=f.size();
        else if(requested<=INT64_MAX)at=requested;
        else if(requested!=UINT64_MAX-1)return finish(iosb,invalid);
    }
    if(f.appendOnly)at=f.size();
    const U n=c.r9.u32,event=c.r4.u32;
    const size_t limit=f.setting->limit;
    if(at>limit || n>limit-at)return finish(iosb,diskFull);
    const auto* data=n?input(c.r8.u32,n):nullptr;
    if(n && !data)return finish(iosb,invalid);
    auto& bytes=f.setting->bytes;
    if(n && at+n>bytes.capacity())bytes.reserve(std::min(limit,std::max(size_t(at+n),bytes.capacity()*2)));
    if(event && !SetReadEvent(*arena,event,false))return finish(iosb,badHandle);
    if(n){
        if(at+n>bytes.size())bytes.resize(size_t(at+n));
        std::memcpy(bytes.data()+at,data,n);
        f.pos=at+n;
        f.setting->dirty=true;
    }
    finish(iosb,0,n);
    if(event){
        if(!SetReadEvent(*arena,event,true))return finish(iosb,badHandle);
        if(!f.synchronous && iosb)return 0x103;
    }
    return 0;
}
U close(U handle){
    if((handle>>24)==0x5au){
        const auto it=files.find(handle);
        if(it==files.end())return badHandle;
        auto file=std::move(it->second);
        files.erase(it);
        // Close cannot report a lost write to this title. A failed save
        // keeps its previous copy on the card and leaves a log entry.
        if(file.writable && file.setting && !persist(*file.setting))
            startupLog.note("Could not write "+file.setting->disk.string());
        return 0;
    }
    if(CloseContentHandle(handle) || CloseNotifyHandle(handle))return 0;
    if(workerHooks.close && workerHooks.close(handle))return 0;
    return CloseEventHandle(handle)?0:badHandle;
}
template<class F> void invoke(PPCContext& c,B* base,F call){
    std::lock_guard lock(mutex);
    if(!arena || arena->Base()!=base){c.r3.u64=invalid;return;}
    try{c.r3.u64=call();}
    catch(const std::bad_alloc&){c.r3.u64=0xc0000017;}
    catch(const std::filesystem::filesystem_error&){c.r3.u64=ioError;}
}
} // namespace file_io
bool BindFiles(guestmem::Arena& memory,const std::filesystem::path& root){
    std::lock_guard lock(file_io::mutex);
    if(!memory.Base() || root.empty() || file_io::arena)return false;
    file_io::mount=std::make_unique<rexfs::Mount>(root);
#ifndef __SWITCH2__
    file_io::volumeRoot=root;
#endif
    file_io::arena=&memory;
    file_io::serial=0;
    for(size_t i=0;i<file_io::names.size();++i){
        auto& slot=file_io::settings[i];
        slot.disk=saves::DeluxeFile(file_io::names[i]);
        slot.present=!slot.disk.empty() && saves::Load(slot.disk,slot.bytes,file_io::settingLimit);
    }
    return true;
}
void UnbindFiles(){
    std::lock_guard lock(file_io::mutex);
    // Leaving through the launcher shortcut can skip the title's own close.
    for(auto& [handle,file]:file_io::files)
        if(file.writable && file.setting)file_io::persist(*file.setting);
    file_io::files.clear();
    file_io::saved.clear();
    file_io::settings={};
    file_io::mount.reset();
#ifndef __SWITCH2__
    file_io::volumeRoot.clear();
#endif
    file_io::arena=nullptr;
}
} // namespace band3::nx2
namespace io=band3::nx2::file_io;
namespace {
void readWithAudio(PPCContext& ctx,uint8_t* base,bool scatter){
    // Bracket page-sized requests. The file service completes the copy
    // and its event notification under one lock inside invoke().
    const bool bulk=ctx.r9.u32>=4096;
    if(bulk)band3::nx2::LoadAudioCheckpoint();
    io::invoke(ctx,base,[&]{return io::read(ctx,scatter);});
    if(bulk)band3::nx2::LoadAudioCheckpoint();
}
}
REX_EXTERN(__imp__NtReadFile){readWithAudio(ctx,base,false);}
REX_EXTERN(__imp__NtReadFileScatter){readWithAudio(ctx,base,true);}
#define NX2_FILE(op,call) REX_EXTERN(__imp__##op){io::invoke(ctx,base,[&]{return io::call;});}
NX2_FILE(NtOpenFile,open(ctx,false))
NX2_FILE(NtCreateFile,open(ctx,true))
NX2_FILE(NtWriteFile,write(ctx))
NX2_FILE(NtQueryVolumeInformationFile,volume(ctx))
NX2_FILE(NtFlushBuffersFile,flush(ctx))
NX2_FILE(NtQueryInformationFile,info(ctx,false))
NX2_FILE(NtSetInformationFile,info(ctx,true))
NX2_FILE(NtQueryFullAttributesFile,attributes(ctx))
NX2_FILE(ObDeleteSymbolicLink,linkStatus(ctx.r3.u32,0,false))
NX2_FILE(ObCreateSymbolicLink,linkStatus(ctx.r3.u32,ctx.r4.u32,true))
NX2_FILE(NtClose,close(ctx.r3.u32))
#undef NX2_FILE
