// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include <rex/ppc/func.h>
#include <span>
namespace band3::nx2 {
// A caller owns the table at image_base + image_size. Each instruction slot
// spans four guest bytes and stores one host pointer. Populate before launch.
bool PopulateDispatch(std::span<PPCFunc*> slots, uint32_t code_base,
                      std::span<const PPCFuncMapping> mappings) noexcept;
bool InstallMainDispatch(std::span<PPCFunc*> slots) noexcept;
}
