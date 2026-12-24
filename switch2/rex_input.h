// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <array>
#include "pads.h"
#include "src/Input/input_system.h"

namespace band3::nx2 {
// Main thread publishes a coherent snapshot. Consumers read it through
// ReXGlue, under band3::input::InputLock just like the desktop frontend.
void PublishPads(const std::array<PadInfo,4>& pads, const std::array<int,4>& instruments);
inline void PublishPads(const std::array<PadInfo,4>& pads,int instrument){
    PublishPads(pads,std::array<int,4>{instrument,instrument,instrument,instrument});
}
void CloseLauncherInput();
}  // namespace band3::nx2
