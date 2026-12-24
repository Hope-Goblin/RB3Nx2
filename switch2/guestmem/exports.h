// SPDX-License-Identifier: GPL-2.0-only
#pragma once
#include "arena.h"

namespace band3::nx2::guestmem {
// Commit all startup ranges first. While bound, this guest owns the arena
// for allocation. Stop guest users before Unbind and before Arena::Reset.
bool Bind(Arena& arena);
// Valid for the current synchronous guest call only. Excludes the host
// dispatch table in both the normal and the mirrored image views.
std::uint8_t* ServiceBytes(std::uint8_t* base,std::uint32_t address,std::size_t length);
void Unbind();
}
