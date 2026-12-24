// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <array>
#include <cstdint>
#include <string>

namespace band3::nx2 {
struct EffectStats {
    // Synapse pitch correction, EQ, compression, delay.
    std::array<uint64_t,4> calls{}, skipped{};
    uint64_t fallback{};
};
void ResetEffectIdle(bool enable);
EffectStats ReadEffectStats();
std::string EffectSummary();
}
