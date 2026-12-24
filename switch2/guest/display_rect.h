// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <cstdint>
namespace band3::nx2 {
struct DisplayRect{
    uint32_t x=0,y=0,width=1280,height=720;
};
inline DisplayRect outputRect{};
}
