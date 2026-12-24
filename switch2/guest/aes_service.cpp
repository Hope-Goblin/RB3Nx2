// SPDX-License-Identifier: GPL-2.0-only
// ReXGlue v0.10.1 kernel services. Only the guest address translation
// differs. Keep the implementation and state layout identical to the SDK.
#include "../guestmem/exports.h"
#include <rex/ppc/context.h>
#include <cstdint>
#include <cstring>
#include <stdexcept>

namespace band3::nx2 {
namespace {
using u32=uint32_t;
template<class T> using ppc_ptr_t=T*;
struct mapped_void {
    uint8_t* data;
    operator uint8_t*() const {return data;}
    template<class T> T as() const {return data;}
};
// Unmodified thirdparty/aes_128 and the two entry points from
// src/kernel/xboxkrnl/xboxkrnl_crypt.cpp. See adjacent licenses.
#include "../vendor/aes_128/aes.c"
#define static_assert_size(T,S) static_assert(sizeof(T)==S)
#include "../vendor/rexglue/aes_entries.inc"
#undef static_assert_size

mapped_void checked(uint8_t* base,u32 address,u32 bytes){
    auto* p=address?guestmem::ServiceBytes(base,address,bytes):nullptr;
    if(!p)throw std::runtime_error("Invalid Xbox AES service buffer");
    return {p};
}
}
REX_EXTERN(__imp__XeCryptAesKey){
    XECRYPT_AES_STATE state{};
    auto dest=checked(base,ctx.r3.u32,sizeof state);
    XeCryptAesKey_entry(&state,checked(base,ctx.r4.u32,16));
    std::memcpy(dest.data,&state,sizeof state);
}
REX_EXTERN(__imp__XeCryptAesCbc){
    const auto size=ctx.r5.u32;
    if(!size)return;
    if(size%16)throw std::runtime_error("Incomplete Xbox AES block");
    XECRYPT_AES_STATE state;
    std::memcpy(&state,checked(base,ctx.r3.u32,sizeof state).data,sizeof state);
    XeCryptAesCbc_entry(&state,checked(base,ctx.r4.u32,size),size,
                        checked(base,ctx.r6.u32,size),checked(base,ctx.r7.u32,16),ctx.r8.u32);
}
}
