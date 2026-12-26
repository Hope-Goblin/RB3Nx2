// SPDX-License-Identifier: GPL-2.0-only
#include "dispatch.h"
#include "stop_trace.h"
#include "module_layout.h" // derived from the local ReXGlue tables by build_guest.py
#include <algorithm>
#include <stdexcept>
#include <cstdio>

namespace band3::nx2 {
bool PopulateDispatch(std::span<PPCFunc*> out,uint32_t base,
                      std::span<const PPCFuncMapping> mappings) noexcept {
    if ((base&3u) || out.empty() || mappings.empty() ||
        out.size()>(0x100000000ull-base)/4) return false;
    size_t last=0;
    for (const auto& entry : mappings) {
        if (!entry.host || entry.guest < base || (entry.guest&3u) ||
            (entry.guest-base)/4 >= out.size() || entry.guest <= last) return false;
        last=entry.guest;
    }
    std::fill(out.begin(),out.end(),nullptr);
    for (const auto& entry : mappings) out[(entry.guest-base)/4]=entry.host;
    return true;
}

bool InstallMainDispatch(std::span<PPCFunc*> slots) noexcept {
    if(slots.size()!=layout::slots || PPCFuncMappings[layout::count].guest ||
       PPCFuncMappings[layout::count].host) return false;
    return PopulateDispatch(slots,layout::base,{PPCFuncMappings,layout::count});
}
}

// The main image is immutable. Additional DLLs and runtime-generated thunks
// will need their own lookup. Fail visibly rather than jumping to a null slot.
PPCFunc* rex::runtime::ResolveIndirectFunction(uint32_t address) {
    using namespace band3::nx2;
    const auto* end=PPCFuncMappings+layout::count;
    const auto* match=std::lower_bound(static_cast<const PPCFuncMapping*>(PPCFuncMappings),
        end,address,[](const PPCFuncMapping& it,uint32_t key){return it.guest<key;});
    if(match!=end && match->guest==address && match->host) return match->host;
    char message[88]{};
    std::snprintf(message,sizeof message,"Unregistered guest address 0x%08x",unsigned(address));
    try{
        startupLog.note("Call chain"+StopTrace(reinterpret_cast<std::uintptr_t>(&rex::runtime::ResolveIndirectFunction)));
    }catch(...){}
    throw std::runtime_error(message);
}
