// SPDX-License-Identifier: GPL-2.0-only
// Standalone ABI check. Link guest/aes_service.cpp. NIST SP 800-38A
// F.2.1/F.2.2, AES-128 CBC, first two blocks.
#include "guestmem/exports.h"
#include <rex/ppc/context.h>
#include <cassert>
#include <cstring>
#include <stdexcept>
#ifdef NDEBUG
#error This test requires assertions
#endif

REX_EXTERN(__imp__XeCryptAesKey);
REX_EXTERN(__imp__XeCryptAesCbc);
static uint8_t ram[1024]{};
namespace band3::nx2::guestmem {
uint8_t* ServiceBytes(uint8_t* base,uint32_t a,size_t n){
    return base==ram && a<sizeof ram && n<=sizeof ram-a?ram+a:nullptr;
}
}
int main(){
    constexpr uint8_t key[]{0x2b,0x7e,0x15,0x16,0x28,0xae,0xd2,0xa6,0xab,0xf7,0x15,0x88,0x09,0xcf,0x4f,0x3c};
    constexpr uint8_t plain[]{
        0x6b,0xc1,0xbe,0xe2,0x2e,0x40,0x9f,0x96,0xe9,0x3d,0x7e,0x11,0x73,0x93,0x17,0x2a,
        0xae,0x2d,0x8a,0x57,0x1e,0x03,0xac,0x9c,0x9e,0xb7,0x6f,0xac,0x45,0xaf,0x8e,0x51};
    constexpr uint8_t cipher[]{
        0x76,0x49,0xab,0xac,0x81,0x19,0xb2,0x46,0xce,0xe9,0x8e,0x9b,0x12,0xe9,0x19,0x7d,
        0x50,0x86,0xcb,0x9b,0x50,0x72,0x19,0xee,0x95,0xdb,0x11,0x3a,0x91,0x76,0x78,0xb2};
    PPCContext c{};
    c.r3.u32=32;c.r4.u32=400;
    std::memcpy(ram+400,key,16);
    __imp__XeCryptAesKey(c,ram);
    c.r4.u32=512;c.r5.u32=32;c.r6.u32=600;c.r7.u32=700;c.r8.u32=1;
    for(int j=0;j<16;++j)ram[700+j]=j;
    std::memcpy(ram+512,plain,32);
    __imp__XeCryptAesCbc(c,ram);
    assert(!std::memcmp(ram+600,cipher,32) && !std::memcmp(ram+700,cipher+16,16));
    for(int j=0;j<16;++j)ram[700+j]=j;
    c.r8.u32=0;c.r5.u32=16;
    for(int j=0;j<2;++j){
        c.r4.u32=c.r6.u32=600+16*j;
        __imp__XeCryptAesCbc(c,ram);
        assert(!std::memcmp(ram+700,cipher+16*j,16));
    }
    assert(!std::memcmp(ram+600,plain,32));
    auto reject=[&](){
        try{__imp__XeCryptAesCbc(c,ram);assert(false);}
        catch(const std::runtime_error&){}
    };
    c.r5.u32=15;reject();
    c.r5.u32=16;c.r6.u32=1010;reject();
    c.r5.u32=0;__imp__XeCryptAesCbc(c,ram);
}
