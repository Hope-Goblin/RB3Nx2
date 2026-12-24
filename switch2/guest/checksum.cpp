// SPDX-License-Identifier: GPL-2.0-only
// Interoperability with the title's existing streaming file checksum calls.
// Digests are calculated by the platform provider and returned verbatim.
// The title alone decides whether its data matches the expected digest.
#include "checksum.h"
#include "../image/metadata.h"
#include "../image/xex.h"
#include <rex/ppc/context.h>
#include <array>
#include <algorithm>
#include <bit>
#include <cstring>
#include <map>
#include <mutex>
#include <stdexcept>
#if defined(__SWITCH2__)
extern "C" {
#include <switch/crypto/sha1.h>
}
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#else
#error Requires a platform checksum provider
#endif

namespace band3::nx2 {
namespace checksums {
using U=uint32_t;
using B=uint8_t;
using Digest=std::array<B,20>;
std::mutex gate;
guestmem::Arena* memory=nullptr;
void check(bool ok,const char* reason){if(!ok)throw std::runtime_error(reason);}
struct Provider{
#if defined(__SWITCH2__)
    Sha1Context context{};
    Provider(){sha1ContextCreate(&context);}
    void add(B* src,U n){if(n)sha1ContextUpdate(&context,src,n);}
    void finish(B* dst){sha1ContextGetHash(&context,dst);}
#elif defined(_WIN32)
    BCRYPT_ALG_HANDLE algorithm=nullptr;
    BCRYPT_HASH_HANDLE hash=nullptr;
    Provider(){
        check(BCryptOpenAlgorithmProvider(&algorithm,BCRYPT_SHA1_ALGORITHM,nullptr,0)>=0,
              "Cannot open the Windows file checksum provider");
        if(BCryptCreateHash(algorithm,&hash,nullptr,0,nullptr,0,0)<0){
            BCryptCloseAlgorithmProvider(algorithm,0);
            throw std::runtime_error("Unable to create file checksum");
        }
    }
    ~Provider(){
        BCryptDestroyHash(hash);
        BCryptCloseAlgorithmProvider(algorithm,0);
    }
    void add(B* p,U n){if(n)check(BCryptHashData(hash,p,n,0)>=0,"File checksum update failed");}
    void finish(B* p){check(BCryptFinishHash(hash,p,20,0)>=0,"File checksum failed");}
#endif
    U size=0;
    Provider(const Provider&)=delete;
    Provider& operator=(const Provider&)=delete;
};
std::map<size_t,Provider> active;
B* span(B* base,U addr,size_t n,bool write){
    check(memory && memory->Base()==base && n,"File checksum service inactive");
    const size_t off=guestmem::Offset(addr);
    constexpr size_t table=image::kImageBase+image::kImageSize;
    check(!(off<table+2*(image::kCodeSize+65536) && off+n>table),"Invalid file checksum source");
    if(write)check(!((off<image::kModuleVariable+4096 && off+n>image::kGuestHeader) ||
                     (off<table && off+n>image::kImageBase+0xe60000) ||
                     (off<image::kImageBase+0xc60000 && off+n>image::kImageBase)),
                     "Invalid file checksum destination");
    auto* p=memory->Translate(addr,n);
    check(p,"Unmapped file checksum memory");
    return p;
}
void store(B* p,U n){auto v=std::byteswap(n);std::memcpy(p,&v,4);}
void publish(B* state,const Provider& p){
    store(state,p.size);
#ifdef __SWITCH2__
    for(unsigned i=0;i<5;++i)store(state+4+4*i,p.context.intermediate_hash[i]);
    std::memcpy(state+24,p.context.buffer,std::min<size_t>(64,p.context.num_buffered));
#endif
}
void verifyCount(const B* state,const Provider& p){
    U count{};std::memcpy(&count,state,4);
    check(std::byteswap(count)==p.size,"Stream checksum state changed");
}
} // namespace checksums
bool BindChecksums(guestmem::Arena& arena){
    std::lock_guard lock(checksums::gate);
    if(checksums::memory || !arena.Base())return false;
    checksums::memory=&arena;
    return true;
}
void UnbindChecksums(){
    std::lock_guard lock(checksums::gate);
    checksums::active.clear();
    checksums::memory=nullptr;
}
REX_EXTERN(__imp__XeCryptShaInit){
    using namespace checksums;
    std::lock_guard lock(gate);
    auto* s=span(base,ctx.r3.u32,88,true);
    const auto key=guestmem::Offset(ctx.r3.u32);
    active.erase(key);
    check(active.size()<256,"Too many live file checksums");
    auto& p=active.try_emplace(key).first->second;
    std::memset(s,0,88);
    publish(s,p);
}
REX_EXTERN(__imp__XeCryptShaUpdate){
    using namespace checksums;
    std::lock_guard lock(gate);
    auto* s=span(base,ctx.r3.u32,88,true);
    auto it=active.find(guestmem::Offset(ctx.r3.u32));
    check(it!=active.end(),"Stream checksum update without initialization");
    auto& p=it->second;
    verifyCount(s,p);
    const U n=ctx.r5.u32;
    if(n)p.add(span(base,ctx.r4.u32,n,false),n);
    p.size+=n;
    publish(s,p);
}
REX_EXTERN(__imp__XeCryptShaFinal){
    using namespace checksums;
    std::lock_guard lock(gate);
    auto* s=span(base,ctx.r3.u32,88,true);
    auto it=active.find(guestmem::Offset(ctx.r3.u32));
    check(it!=active.end(),"Stream checksum final without initialization");
    verifyCount(s,it->second);
    Digest digest{};
    const auto n=std::min<U>(20,ctx.r5.u32);
    B* out=n?span(base,ctx.r4.u32,n,true):nullptr;
    it->second.finish(digest.data());
    active.erase(it);
    std::memcpy(s+4,digest.data(),20);
    if(n)std::memcpy(out,digest.data(),n);
}
REX_EXTERN(__imp__XeCryptSha){
    using namespace checksums;
    std::lock_guard lock(gate);
    Provider p;
    auto add=[&](U a,U n){if(n)p.add(span(base,a,n,false),n);};
    add(ctx.r3.u32,ctx.r4.u32);add(ctx.r5.u32,ctx.r6.u32);add(ctx.r7.u32,ctx.r8.u32);
    Digest digest{};
    p.finish(digest.data());
    const auto n=std::min<U>(20,ctx.r10.u32);
    if(n)std::memcpy(span(base,ctx.r9.u32,n,true),digest.data(),n);
}
} // namespace band3::nx2
