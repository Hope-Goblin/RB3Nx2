// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "../guestmem/arena.h"
#include <filesystem>
namespace band3::nx2 {
// Bind after installing the PPC dispatch table and binding image metadata.
// Kernel modules expose only ordinal thunks already mapped in this image.
// Unbind before releasing the metadata page or arena.
bool BindModules(guestmem::Arena&,const std::filesystem::path&);
void UnbindModules();
}
