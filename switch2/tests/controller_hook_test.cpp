// SPDX-License-Identifier: GPL-2.0-only
// Link the real TU5 controller hook and the upstream instrument definitions.
#include <rex/ppc/context.h>
#include "src/Input/instruments.h"
#include "../guestmem/exports.h"
#include <cassert>
#include <cstdio>

// Other hooks in the translation unit must never be invoked in this test.
namespace band3::nx2::guestmem {
uint8_t* ServiceBytes(uint8_t*,uint32_t,size_t){ assert(false); return nullptr; }
}
void ControllerHook(PPCRegister&);
int main(){
    using namespace band3::input;
    for (unsigned type=0;type<256;++type){
        PPCRegister subtype{};
        subtype.u64=type;
        ControllerHook(subtype);
        if (type==kSubtypeGamepad || IsRb3InstrumentSubtype(type))
            assert(subtype.u64==type);
        else
            assert(subtype.u64==kSubtypeGuitarAlternate);
    }
    std::puts("PASS standard pad and instrument subtypes through the TU5 controller hook");
}
