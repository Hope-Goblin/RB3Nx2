// SPDX-License-Identifier: GPL-2.0-only
// Bone, camera and scene transforms all pass through these three TU5 leaves.
#include "matrix_math.h"
#include "../startup_log.h"
#include "../guestmem/fold.h"
#include "../guestmem/exports.h"
#include <rex/ppc/context.h>
#include <cstdlib>

REX_EXTERN(__imp___Multiply_Matrix3);
REX_EXTERN(__imp__rb3_Multiply_824EF508);
REX_EXTERN(__imp__rb3_Multiply_8227DE10);
namespace {
using namespace band3::nx2;
using U=uint32_t;
// One object never crosses an alias boundary, so its first byte places it.
uint8_t* at(uint8_t* base,U address){return base+guestmem::Offset(address);}
#ifdef BAND3_NX2_FULL_HOST
// Run the original as well and stop at the first different bit.
void compare(PPCContext& ctx,uint8_t* base,PPCFunc* original,unsigned bytes,
             void (*native)(const uint8_t*,const uint8_t*,uint8_t*)){
    static const bool legacy=std::getenv("NX2_TEST_LEGACY_MATH")!=nullptr;
    static const bool check=std::getenv("NX2_TEST_COMPARE_MATH")!=nullptr;
    const auto *a=at(base,ctx.r3.u32),*b=at(base,ctx.r4.u32);
    auto* d=at(base,ctx.r5.u32);
    ctx.fpscr.disableFlushMode();
    if(legacy){original(ctx,base);return;}
    if(!check){native(a,b,d);return;}
    // The three pointers may name the same or neighbouring objects.
    uint8_t before[3][64],mine[64];
    const unsigned inputs=bytes>16?bytes:64;
    std::memcpy(before[0],a,bytes);std::memcpy(before[1],b,inputs);std::memcpy(before[2],d,bytes);
    native(a,b,d);
    std::memcpy(mine,d,bytes);
    std::memcpy(d,before[2],bytes);
    if(std::memcmp(a,before[0],bytes) || std::memcmp(b,before[1],inputs))std::abort();
    original(ctx,base);
    for(unsigned i=0;i<bytes;i+=16)if(std::memcmp(mine+i,d+i,12)){
        startupLog.note("MATH MISMATCH");
        std::abort();
    }
    static unsigned long long checked=0;
    if(!(++checked%1000000))startupLog.note("Matched "+std::to_string(checked)+" native transforms");
}
#else
template<class F> void run(PPCContext& ctx,uint8_t* base,F native){
    ctx.fpscr.disableFlushMode();
    native(at(base,ctx.r3.u32),at(base,ctx.r4.u32),at(base,ctx.r5.u32));
}
#endif
}
#ifdef BAND3_NX2_FULL_HOST
#define NX2_RUN(name,bytes,fn) compare(ctx,base,__imp__##name,bytes,matrix_math::fn)
#else
#define NX2_RUN(name,bytes,fn) run(ctx,base,matrix_math::fn)
#endif
REX_EXTERN(_Multiply_Matrix3){NX2_RUN(_Multiply_Matrix3,48,rotate);}
REX_EXTERN(rb3_Multiply_824EF508){NX2_RUN(rb3_Multiply_824EF508,64,transform);}
REX_EXTERN(rb3_Multiply_8227DE10){NX2_RUN(rb3_Multiply_8227DE10,16,apply);}
