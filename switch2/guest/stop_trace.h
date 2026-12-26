// SPDX-License-Identifier: GPL-2.0-only
// The program's own call chain, written to the log when the title jumps to
// an address that holds no code. The log otherwise only has the last return
// address, which does not say which screen or thread led there.
// Positions count from ResolveIndirectFunction, so a log shows no addresses
// of the running system. The ELF file of the same build turns them into names.
#pragma once
#include "../startup_log.h"
#include <cstdint>
#include <cstdio>
#include <string>
#if defined(__SWITCH2__) || defined(__linux__)
#include <unwind.h>
#endif

namespace band3::nx2 {
inline std::string StopTrace(std::uintptr_t origin){
    struct State {std::string text;std::uintptr_t origin;unsigned count;} state{{},origin,0};
#if defined(__SWITCH2__) || defined(__linux__)
    _Unwind_Backtrace([](_Unwind_Context* context,void* data){
        auto& s=*static_cast<State*>(data);
        const auto at=static_cast<std::uintptr_t>(_Unwind_GetIP(context));
        if(!at || s.count>=48)return _URC_END_OF_STACK;
        const bool before=at<s.origin;
        char part[24];
        std::snprintf(part,sizeof part," %c%llx",before?'-':'+',
                      static_cast<unsigned long long>(before?s.origin-at:at-s.origin));
        s.text+=part;
        ++s.count;
        return _URC_NO_REASON;
    },&state);
#endif
    return state.text;
}
}
