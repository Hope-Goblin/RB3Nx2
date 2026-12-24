// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../guest/display_rect.h"
#include <cstdint>

// The optional game module owns the driver. The stand-alone launcher
// has no dependency on Vulkan or the title.
namespace band3::nx2 {
inline bool vulkanDisplayActive=false;
struct GpuDisplay {
    bool (*present)(const uint32_t*,uint32_t,uint32_t,DisplayRect);
    void (*close)();
};
}
