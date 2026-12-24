// SPDX-License-Identifier: GPL-2.0-only
// XEX module registry. Conventions from ReXGlue 0.10.1 xboxkrnl_modules.cpp.
// Only the translated executable and its resident kernel imports are exposed.
#include "modules.h"
#include "../image/metadata.h"
#include "../image/xex.h"
#include "../rexfs/mount.h"
#include <rex/ppc/context.h>
#include <bit>
#include <cstring>
#include <cstdio>
#include <mutex>
#include <string>
#include <stdexcept>
#include <memory>
#include <array>
#include <map>
#include <string_view>
namespace band3::nx2 {
namespace modules {
using U=uint32_t;
constexpr U invalid=0xc000000du,bad_handle=0xc0000008u,absent=0xc000000fu;
std::mutex gate;
guestmem::Arena* arena=nullptr;
std::unique_ptr<rexfs::Mount> root;
constexpr U missing_export=0xc0000263u;
constexpr U xam=image::kModuleVariable+0x800,kernel=xam+0x100;
constexpr U table=image::kImageBase+image::kImageSize;
static_assert(xam>=image::kCommandLine+image::kCommandLineBytes);
static_assert(kernel+0x100<=image::kModuleVariable+guestmem::Arena::kPage);
static_assert(sizeof(PPCFunc*)==8);
struct Module {
    U address;
    std::string_view name;
    uint16_t refs=0;
    std::map<U,U> exports;
};
std::array<Module,3> registry{{
    {xam,"xam.xex",0,{}},{kernel,"xboxkrnl.exe",0,{}},
    {image::kModuleEntry,"default.xex",0,{}}
}};
Module* byHandle(U handle){
    for(auto& m:registry)if(m.address==handle)return &m;
    return nullptr;
}
U word(const uint8_t* p){
    U n;
    std::memcpy(&n,p,4);
    return std::byteswap(n);
}
// The installed dispatch array is populated exclusively from PPCFuncMappings
// before BindModules. Each 4-byte guest instruction has one 8-byte host slot.
// Snapshot guest PCs only. A guest never receives a native function pointer.
using Exports=std::array<std::map<U,U>,2>;
bool imports(guestmem::Arena& memory,Exports& out){
    using namespace image;
    auto* main=memory.Translate(kModuleEntry,0x64);
    auto* h=memory.Translate(kGuestHeader,24);
    if(!main || word(main+0x58)!=kGuestHeader || !h || word(h)!=0x58455832)return false;
    const U size=word(h+8),fields=word(h+20);
    if(fields>128 || size<24+fields*8 || size>kModuleVariable-kGuestHeader ||
       !memory.Translate(kGuestHeader,size))return false;
    U offset=0;
    for(U i=0;i<fields;++i){
        if(word(h+24+8*i)!=0x103ff)continue;
        if(offset)return false;
        offset=word(h+28+8*i);
    }
    if((offset&3) || offset<24+fields*8 || offset>size-12)return false;
    const auto* libs=h+offset;
    const U total=word(libs),strings=word(libs+4),names=word(libs+8);
    if(total<12 || total>size-offset || strings>total-12 || (strings&3) || names!=2)return false;
    U at=12;
    for(U i=0;i<names;++i){
        const auto name=registry[i].name;
        const U length=U(name.size()+1);
        if(at>12+strings || length>12+strings-at ||
           std::memcmp(libs+at,name.data(),length)!=0)return false;
        at=(at+length+3)&~3u;
    }
    std::array<bool,2> seen{};
    for(at=12+strings;at<total;){
        if(total-at<40)return false;
        const auto* lib=libs+at;
        const U bytes=word(lib),indexes=word(lib+36);
        const U index=(indexes>>16)&255,n=indexes&0xffff;
        if(index>=names || seen[index] || bytes!=40+4*n || bytes>total-at)return false;
        seen[index]=true;
        for(U i=0;i<n;++i){
            const U pc=word(lib+40+4*i);
            if((pc&3) || pc<kImageBase || pc>table-4)return false;
            auto* record=memory.Translate(pc,4);
            if(!record)return false;
            // Import data records, including already bound kernel variables,
            // are not call targets even when the low half matches an ordinal.
            const U tag=word(record);
            if((tag>>24)!=1)continue;
            const U ordinal=tag&0xffff;
            if(((tag>>16)&255)!=index || !ordinal ||
               pc<kCodeBase || pc>=kCodeBase+kCodeSize)return false;
            auto* slot=memory.Translate(table+2*(pc-kCodeBase),sizeof(PPCFunc*));
            if(!slot)continue;
            PPCFunc* fn=nullptr;
            std::memcpy(&fn,slot,sizeof(fn));
            if(fn)out[index].try_emplace(ordinal,pc);
        }
        at+=bytes;
    }
    return !out[0].empty() && !out[1].empty();
}
uint8_t* range(U a,size_t n,bool writing=false){
    const auto offset=guestmem::Offset(a);
    if(offset<table+(image::kCodeSize+65536)*2 && offset+n>table)return nullptr;
    if(writing && ((offset<image::kModuleVariable+4096 && offset+n>image::kGuestHeader)||
       (offset<image::kImageBase+0xc60000 && offset+n>image::kImageBase)||
       (offset<table && offset+n>image::kImageBase+0xe60000)))return nullptr;
    return arena->Translate(a,n);
}
bool nameAt(U address,std::string& text){
    for(U i=0; i<512 && address<=UINT32_MAX-i; ++i){
        auto* p=range(address+i,1);
        if(!p)return false;
        if(!*p)return i!=0;
        if(*p<32 || *p>126)return false;
        char c=char(*p);
        if(c=='\\')c='/';
        if(c>='A' && c<='Z')c+='a'-'A';
        text+=c;
    }
    return false;
}
void count(Module& module,uint16_t value){
    auto* p=arena->Translate(module.address+0x40,2);
    if(!p)throw std::runtime_error("Lost loader table");
    module.refs=value;
    p[0]=uint8_t(value>>8);p[1]=uint8_t(value);
}
void store(uint8_t* dst,U value){
    value=std::byteswap(value);
    std::memcpy(dst,&value,sizeof(value));
}
void initKernel(Module& module){
    auto* entry=arena->Translate(module.address,0x100);
    std::memset(entry,0,0x100);
    // X_LDR_DATA_TABLE_ENTRY full and base UNICODE_STRING names.
    // These resident services have no separate guest executable image.
    const U bytes=U(module.name.size()*2);
    for(U i=0;i<module.name.size();++i)entry[0x81+2*i]=uint8_t(module.name[i]);
    for(U at:{0x24u,0x2cu}){
        store(entry+at,(bytes<<16)|(bytes+2));
        store(entry+at+4,module.address+0x80);
    }
    count(module,1);
}
U find(PPCContext& c,uint8_t* base,bool load){
    std::lock_guard lock(gate);
    if(!arena || arena->Base()!=base)return invalid;
    const U result=load?c.r6.u32:c.r4.u32;
    auto* p=range(result,4,true);
    if(!p || (result&3))return invalid;
    std::string name;
    if(!c.r3.u32 && !load)name="default.xex";
    else if(!nameAt(c.r3.u32,name))return invalid;
    store(p,0);
#ifdef BAND3_NX2_FULL_HOST
    std::printf("Module %s %s\n",load?"load":"query",name.c_str());
#endif
    Module* module=nullptr;
    if(name=="game:/default.xex" || name=="default.xex" || name=="default")module=&registry[2];
    else if(name=="xam.xex" || name=="xam")module=&registry[0];
    else if(name=="xboxkrnl.exe" || name=="xboxkrnl")module=&registry[1];
    if(!module){
        if(load && root->Readable(name))
            throw std::runtime_error("Untranslated auxiliary image "+name);
        return load?absent:0x490;
    }
    if(load){
        if(module->refs==UINT16_MAX)return 0xc0000095u;
        count(*module,uint16_t(module->refs+1));
    }
    store(p,module->address);
    return 0;
}
} // namespace modules
bool BindModules(guestmem::Arena& memory,const std::filesystem::path& path){
    std::lock_guard lock(modules::gate);
    if(modules::arena || path.empty() || !memory.Translate(modules::xam,0x200))return false;
    modules::Exports exports;
    if(!modules::imports(memory,exports))return false;
    modules::root=std::make_unique<rexfs::Mount>(path);
    modules::arena=&memory;
    for(size_t i=0;i<exports.size();++i){
        modules::registry[i].exports.swap(exports[i]);
        modules::initKernel(modules::registry[i]);
    }
    modules::count(modules::registry[2],1);
    return true;
}
void UnbindModules(){
    std::lock_guard lock(modules::gate);
    if(!modules::arena)return;
    for(auto& m:modules::registry){
        m.refs=0;
        m.exports.clear();
        if(auto* p=modules::arena->Translate(m.address,0x64)){
            if(m.address==image::kModuleEntry)p[0x40]=p[0x41]=0;
            else std::memset(p,0,0x100);
        }
    }
    modules::arena=nullptr;
    modules::root.reset();
}
REX_EXTERN(__imp__XexGetModuleHandle){ctx.r3.u64=modules::find(ctx,base,false);}
REX_EXTERN(__imp__XexLoadImage){ctx.r3.u64=modules::find(ctx,base,true);}
REX_EXTERN(__imp__XexGetProcedureAddress){
    using namespace modules;
    std::lock_guard lock(gate);
    if(!arena || arena->Base()!=base){ctx.r3.u64=invalid;return;}
    auto* m=byHandle(ctx.r3.u32?ctx.r3.u32:image::kModuleEntry);
    if(!m){ctx.r3.u64=bad_handle;return;}
    auto* dst=range(ctx.r5.u32,4,true);
    if(!dst || (ctx.r5.u32&3)){ctx.r3.u64=invalid;return;}
    const U ordinal=ctx.r4.u32;
    const auto it=m->exports.find(ordinal);
    const U pc=it==m->exports.end()?0:it->second;
    store(dst,pc);
#ifdef BAND3_NX2_FULL_HOST
    std::printf("Module %s export 0x%x -> 0x%x\n",m->name.data(),ordinal,pc);
#endif
    ctx.r3.u64=pc?0:missing_export;
}
REX_EXTERN(__imp__XexUnloadImage){
    using namespace modules;
    std::lock_guard lock(gate);
    auto* m=byHandle(ctx.r3.u32);
    if(!arena || arena->Base()!=base || !m){
        ctx.r3.u64=bad_handle;
        return;
    }
    // ReXGlue keeps kernel modules resident, including their reference count.
    if(m->address==image::kModuleEntry){
        if(m->refs<=1){ctx.r3.u64=bad_handle;return;}
        count(*m,uint16_t(m->refs-1));
    }
    ctx.r3.u64=0;
}
} // namespace band3::nx2
