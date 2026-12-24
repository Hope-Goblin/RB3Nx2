// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../guestmem/arena.h"
#include <bit>
#include <cstdint>
#include <cstring>
#include <optional>

namespace band3::nx2 {
// GamePanel::UpdateNowBar calls TaskMgr::Seconds(&TheTaskMgr, 1) at
// 0x8269519c. This reads the song clock used by the title's own timer.
// Never invoke game code or change playback speed to measure progress.
inline std::optional<int32_t> SongClockMs(const guestmem::Arena& arena) noexcept {
    auto read=[](const uint8_t* p){
        uint32_t v;
        std::memcpy(&v,p,4);
        return std::byteswap(v);
    };
    const auto* ptr=arena.Translate(0x82e051a0u+40,4);
    if(!ptr)return {};
    const uint32_t unit=read(ptr);
    if(!unit || (unit&3))return {};
    const auto* p=arena.Translate(unit,20);
    if(!p)return {};
    const float t=std::bit_cast<float>(read(p+16));
    // Negative time is allowed for a count-in. Reject non-finite values.
    if(!(t>=-60.f && t<=86400.f))return {};
    return int32_t(double(t)*1000.0);
}
}
